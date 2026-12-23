#include <cstdint>
#include <cstring>

#include "Mailbox.h"
#include "kickcat/CoE/mailbox/response.h"
#include "protocol.h"

namespace kickcat::mailbox::response
{
    // SDO and SDO information aborts: CoE header, service header, abort code
    constexpr uint16_t ABORT_LEN = sizeof(CoE::Header) + sizeof(CoE::ServiceData) + sizeof(uint32_t);

    std::shared_ptr<AbstractMessage> createSDOMessage(Mailbox* mbx, std::vector<uint8_t>&& raw_message)
    {
        auto const* header = pointData<mailbox::Header>(raw_message.data());
        if (header->type != mailbox::Type::CoE)
        {
            return nullptr;
        }

        // The received buffer -- not the announced len -- is what bounds the reads below: a
        // mailbox message shorter than the CoE header it claims to carry must be refused before
        // the service field is read.
        if (raw_message.size() < (sizeof(mailbox::Header) + sizeof(CoE::Header)))
        {
            return std::make_shared<MailboxErrorMessage>(
                mbx, std::move(raw_message), mailbox::Error::SIZE_TOO_SHORT);
        }

        auto const* coe = pointData<CoE::Header>(header);
        switch (coe->service)
        {
            case CoE::Service::SDO_REQUEST:
            {
                if (raw_message.size() < (sizeof(mailbox::Header) + sizeof(CoE::Header) + sizeof(CoE::ServiceData)))
                {
                    return std::make_shared<MailboxErrorMessage>(
                        mbx, std::move(raw_message), mailbox::Error::SIZE_TOO_SHORT);
                }
                return std::make_shared<SDOMessage>(mbx, std::move(raw_message));
            }
            case CoE::Service::EMERGENCY:
            case CoE::Service::SDO_RESPONSE:
            case CoE::Service::TxPDO:
            case CoE::Service::RxPDO:
            case CoE::Service::TxPDO_REMOTE_REQUEST:
            case CoE::Service::RxPDO_REMOTE_REQUEST:
            {
                return nullptr;
            }
            case CoE::Service::SDO_INFORMATION:
            {
                if (raw_message.size() < (sizeof(mailbox::Header) + sizeof(CoE::Header) + sizeof(CoE::ServiceDataInfo)))
                {
                    return std::make_shared<MailboxErrorMessage>(
                        mbx, std::move(raw_message), mailbox::Error::SIZE_TOO_SHORT);
                }
                return std::make_shared<SDOInformationMessage>(mbx, std::move(raw_message));
            }

            default:
            {
                return std::make_shared<MailboxErrorMessage>(
                    mbx, std::move(raw_message), mailbox::Error::INVALID_HEADER);
            }
        }
    }


    SDOMessage::SDOMessage(Mailbox* mbx, std::vector<uint8_t>&& raw_message)
        : AbstractMessage{mbx}
        , request_size_{raw_message.size()}
    {
        data_ = std::move(raw_message);
        data_.resize(std::max(request_size_, replySize()));

        header_  = pointData<mailbox::Header>(data_.data());
        coe_     = pointData<CoE::Header>(header_);
        sdo_     = pointData<CoE::ServiceData>(coe_);
        payload_ = pointData<uint8_t>(sdo_);
    }

    void SDOMessage::abort(uint32_t code)
    {
        coe_->service = CoE::Service::SDO_REQUEST;
        sdo_->command = CoE::SDO::request::ABORT;
        header_->len  = ABORT_LEN;
        std::memcpy(pointData<uint8_t>(sdo_), &code, sizeof(uint32_t)); // payload_ may have moved past the size

        reply(std::move(data_));
    }

    ProcessingResult SDOMessage::process()
    {
        if (segmented_entry_ != nullptr)
        {
            // a segmented upload is in progress; its segments are handled by process(raw_message)
            return ProcessingResult::NOOP;
        }

        if (header_->len < (sizeof(mailbox::Header) + sizeof(CoE::ServiceData)))
        {
            replyError(std::move(data_), mailbox::Error::SIZE_TOO_SHORT);
            return ProcessingResult::FINALIZE;
        }

        // ETG.1000.6 Table 109: the command specifier is checked on reception, before any object
        // lookup, so the answer does not depend on the dictionary.
        if (sdo_->command > CoE::SDO::request::UPLOAD_SEGMENTED)
        {
            // Above 3 is not a client service (4 is the server's own abort): invalid header.
            replyError(std::move(data_), mailbox::Error::INVALID_HEADER);
            return ProcessingResult::FINALIZE;
        }

        if ((sdo_->command == CoE::SDO::request::DOWNLOAD_SEGMENTED)
         or (sdo_->command == CoE::SDO::request::UPLOAD_SEGMENTED))
        {
            // A segment with no transfer in progress: process(raw_message) serves the ones that
            // belong to a transfer, so reaching here is out of sequence.
            abort(CoE::SDO::abort::COMMAND_SPECIFIER_INVALID);
            return ProcessingResult::FINALIZE;
        }

        auto [object, entry] = findObject(mailbox_->getDictionary(), sdo_->index, sdo_->subindex);
        if (object == nullptr)
        {
            abort(CoE::SDO::abort::OBJECT_DOES_NOT_EXIST);
            return ProcessingResult::FINALIZE;
        }

        if (entry == nullptr)
        {
            abort(CoE::SDO::abort::SUBINDEX_DOES_NOT_EXIST);
            return ProcessingResult::FINALIZE;
        }

        if (sdo_->complete_access == 1)
        {
            if (sdo_->subindex > 1)
            {
                abort(CoE::SDO::abort::UNSUPPORTED_ACCESS);
                return ProcessingResult::FINALIZE;
            }

            switch (sdo_->command)
            {
                case CoE::SDO::request::UPLOAD:   { return uploadComplete  (object); }
                case CoE::SDO::request::DOWNLOAD: { return downloadComplete(object); }
            }
        }

        switch (sdo_->command)
        {
            case CoE::SDO::request::UPLOAD:   { return upload(entry);   }
            case CoE::SDO::request::DOWNLOAD: { return download(entry); }
        }

        return ProcessingResult::NOOP;
    }

    ProcessingResult SDOMessage::process(std::vector<uint8_t> const& raw_message)
    {
        if (segmented_entry_ == nullptr)
        {
            return ProcessingResult::NOOP; // not serving a segmented upload
        }

        // Both the buffer and the announced len must cover the CoE service data before coe/sdo
        // are dereferenced: the segment payload below is located from len.
        constexpr std::size_t MIN_SIZE = sizeof(mailbox::Header) + sizeof(CoE::Header) + sizeof(CoE::ServiceData);
        if (raw_message.size() < MIN_SIZE)
        {
            return ProcessingResult::NOOP;
        }

        auto const* header = pointData<mailbox::Header>(raw_message.data());
        if ((header->len < 10) or (header->type != mailbox::Type::CoE))
        {
            return ProcessingResult::NOOP;
        }

        auto const* coe = pointData<CoE::Header>(header);
        auto const* sdo = pointData<CoE::ServiceData>(coe);
        if (coe->service != CoE::Service::SDO_REQUEST)
        {
            return ProcessingResult::NOOP;
        }

        if (sdo->command == CoE::SDO::request::ABORT)
        {
            // Abort SDO Transfer from the client: the transfer is over and nothing is answered
            segmented_entry_ = nullptr;
            return ProcessingResult::FINALIZE;
        }

        if (sdo->command == CoE::SDO::request::DOWNLOAD_SEGMENTED)
        {
            return downloadSegment(header, sdo);
        }

        if (sdo->command != CoE::SDO::request::UPLOAD_SEGMENTED)
        {
            return ProcessingResult::NOOP;
        }

        // header_/sdo_/payload_ are stale: data_ was moved out with the initiate reply. Build the
        // segment in a fresh buffer.
        std::vector<uint8_t> resp(replySize(), 0);
        auto* rheader = pointData<mailbox::Header>(resp.data());
        auto* rcoe    = pointData<CoE::Header>(rheader);
        auto* rsdo    = pointData<CoE::ServiceData>(rcoe);
        rheader->address = header->address;
        rheader->type    = mailbox::Type::CoE;

        if (sdo->complete_access != segmented_toggle_)
        {
            rcoe->service = CoE::Service::SDO_REQUEST;
            rsdo->command = CoE::SDO::request::ABORT;
            rheader->len  = ABORT_LEN;
            uint32_t const code = CoE::SDO::abort::TOGGLE_BIT_NOT_ALTERNATED;
            std::memcpy(pointData<uint8_t>(rsdo), &code, sizeof(uint32_t));
            reply(std::move(resp));
            segmented_entry_ = nullptr;
            return ProcessingResult::FINALIZE;
        }

        uint32_t const total     = (segmented_entry_->bitlen + 7u) / 8u;
        uint32_t const remaining = total - segmented_offset_;
        uint32_t const max_seg   = static_cast<uint32_t>(resp.size()) - 9;
        uint32_t chunk = remaining;
        if (chunk > max_seg)
        {
            chunk = max_seg;
        }

        uint8_t* seg = reinterpret_cast<uint8_t*>(rsdo) + 1; // resp is zero-init, padding stays 0
        std::memcpy(seg, reinterpret_cast<uint8_t const*>(segmented_entry_->data) + segmented_offset_, chunk);

        rcoe->service         = CoE::Service::SDO_RESPONSE;
        rsdo->command         = CoE::SDO::response::UPLOAD_SEGMENTED;
        rsdo->complete_access = segmented_toggle_;          // echo the toggle
        rheader->len          = CoE::setSegmentLength(rsdo, chunk);

        segmented_offset_ += chunk;
        bool const is_last = (segmented_offset_ == total);
        rsdo->size_indicator = 0;
        if (is_last)
        {
            rsdo->size_indicator = 1; // More Follows: this is the last segment
        }

        reply(std::move(resp));
        segmented_toggle_ = not segmented_toggle_;

        if (is_last)
        {
            afterHooks(CoE::Access::READ, segmented_entry_);
            segmented_entry_ = nullptr;
            return ProcessingResult::FINALIZE;
        }
        return ProcessingResult::FINALIZE_AND_KEEP;
    }

    ProcessingResult SDOMessage::downloadSegment(mailbox::Header const* header, CoE::ServiceData const* sdo)
    {
        std::vector<uint8_t> resp(replySize(), 0);
        auto* rheader = pointData<mailbox::Header>(resp.data());
        auto* rcoe    = pointData<CoE::Header>(rheader);
        auto* rsdo    = pointData<CoE::ServiceData>(rcoe);
        rheader->address = header->address;
        rheader->type    = mailbox::Type::CoE;

        auto abortWith = [&](uint32_t code)
        {
            rcoe->service = CoE::Service::SDO_REQUEST;
            rsdo->command = CoE::SDO::request::ABORT;
            rheader->len  = ABORT_LEN;
            std::memcpy(pointData<uint8_t>(rsdo), &code, sizeof(uint32_t));
            reply(std::move(resp));
            segmented_entry_ = nullptr;
            return ProcessingResult::FINALIZE;
        };

        if (sdo->complete_access != segmented_toggle_)
        {
            return abortWith(CoE::SDO::abort::TOGGLE_BIT_NOT_ALTERNATED);
        }

        uint8_t const* seg = reinterpret_cast<uint8_t const*>(sdo) + 1;
        uint32_t size = CoE::segmentDataLength(header->len, sdo);
        if ((segmented_offset_ + size) > ((segmented_entry_->bitlen + 7u) / 8u))
        {
            return abortWith(CoE::SDO::abort::DATA_TYPE_LENGTH_MISMATCH);
        }

        std::memcpy(reinterpret_cast<uint8_t*>(segmented_entry_->data) + segmented_offset_, seg, size);
        segmented_offset_ += size;

        rcoe->service         = CoE::Service::SDO_RESPONSE;
        rsdo->command         = CoE::SDO::response::DOWNLOAD_SEGMENTED;
        rsdo->complete_access = segmented_toggle_; // echo the toggle
        rheader->len          = sizeof(CoE::Header) + 1;
        reply(std::move(resp));
        segmented_toggle_ = not segmented_toggle_;

        if (sdo->size_indicator) // More Follows == 1 -> last segment
        {
            afterHooks(CoE::Access::WRITE, segmented_entry_);
            segmented_entry_ = nullptr;
            return ProcessingResult::FINALIZE;
        }
        return ProcessingResult::FINALIZE_AND_KEEP;
    }

    bool SDOMessage::isUploadAuthorized(CoE::Entry* entry)
    {
        //TODO: handle also other READ mode (depending on current state)
        return (entry->access & CoE::Access::READ);
    }

    bool SDOMessage::isDownloadAuthorized(CoE::Entry* entry)
    {
        return (entry->access & CoE::Access::WRITE);
    }

    ProcessingResult SDOMessage::upload(CoE::Entry* entry)
    {
        if (not isUploadAuthorized(entry))
        {
            abort(CoE::SDO::abort::READ_WRITE_ONLY_ACCESS);
            return ProcessingResult::FINALIZE;
        }

        beforeHooks(CoE::Access::READ, entry);

        // non-null is guaranteed by CoE::validateDictionary() (build-time gate)

        uint32_t size = (entry->bitlen + 7u) / 8u;  // sub-byte types (BOOL/bitN) occupy 1 byte
        header_->len  = sizeof(mailbox::Header) + sizeof(CoE::ServiceData);
        sdo_->size_indicator = 1;   // always 1 on upload response
        coe_->service = CoE::Service::SDO_RESPONSE;
        sdo_->command = CoE::SDO::response::UPLOAD;

        if (size <= 4)
        {
            // expedited
            sdo_->transfer_type = 1;
            sdo_->block_size    = 4 - size;
            std::memcpy(payload_, entry->data, size);
            reply(std::move(data_));
            afterHooks(CoE::Access::READ, entry);
            return ProcessingResult::FINALIZE;
        }

        sdo_->transfer_type = 0;
        std::memcpy(payload_, &size, sizeof(uint32_t)); // complete size

        uint32_t const single_frame_max = static_cast<uint32_t>(replySize()) - 16;
        if (size <= single_frame_max)
        {
            // normal: complete size + all data in a single mailbox frame
            header_->len += size;
            std::memcpy(payload_ + sizeof(uint32_t), entry->data, size);
            reply(std::move(data_));
            afterHooks(CoE::Access::READ, entry);
            return ProcessingResult::FINALIZE;
        }

        // ETG.1000.6 Tables 38/39: reply with the size-only initiate and keep this message alive
        // to serve the segment requests that follow
        segmented_entry_  = entry;
        segmented_offset_ = 0;
        segmented_toggle_ = false;
        reply(std::move(data_));
        return ProcessingResult::FINALIZE_AND_KEEP;
    }

    ProcessingResult SDOMessage::uploadComplete(CoE::Object* object)
    {
        sdo_->size_indicator = 1;   // always 1 on upload response
        sdo_->transfer_type = 0;    // complete access -> not expedited

        if (object->entries.empty() or sdo_->subindex >= object->entries.size()
            or object->entries.at(0).data == nullptr)
        {
            abort(CoE::SDO::abort::SUBINDEX_DOES_NOT_EXIST);
            return ProcessingResult::FINALIZE;
        }
        uint32_t size = 0;
        uint8_t number_of_entries = *(uint8_t*)object->entries.at(0).data;
        uint16_t skip_offset = object->entries.at(sdo_->subindex).bitoff / 8;
        std::size_t const payload_capacity = replySize() - 16;

        for (uint32_t i = sdo_->subindex; i <= number_of_entries; ++i)
        {
            // Sparse RECORD or sub-0 overreports: stop before reading past the dense vector.
            if (i >= object->entries.size())
            {
                abort(CoE::SDO::abort::UNSUPPORTED_ACCESS);
                return ProcessingResult::FINALIZE;
            }
            auto* entry = &object->entries.at(i);
            if (not isUploadAuthorized(entry))
            {
                abort(CoE::SDO::abort::READ_WRITE_ONLY_ACCESS);
                return ProcessingResult::FINALIZE;
            }

            uint16_t entry_size = (entry->bitlen + 7) / 8;  // sub-byte entries occupy 1 byte
            uint16_t entry_byte = entry->bitoff / 8;
            // Inconsistent ESI/object layout must not drive an out-of-bounds write.
            if (entry_byte < skip_offset or (4u + (entry_byte - skip_offset) + entry_size) > payload_capacity)
            {
                abort(CoE::SDO::abort::GENERAL_ERROR);
                return ProcessingResult::FINALIZE;
            }
            uint16_t entry_off = entry_byte - skip_offset;

            beforeHooks(CoE::Access::READ, entry);
            std::memcpy(payload_ + 4 + entry_off, entry->data, entry_size);
            size = entry_size + entry_off; // only record the last position + last entry size
            afterHooks(CoE::Access::READ, entry);
        }

        std::memcpy(payload_, &size, 4);

        header_->len  = sizeof(mailbox::Header) + sizeof(CoE::ServiceData) + size;
        coe_->service = CoE::Service::SDO_RESPONSE;
        sdo_->command = CoE::SDO::response::UPLOAD;
        reply(std::move(data_));
        return ProcessingResult::FINALIZE;
    }

    ProcessingResult SDOMessage::download(CoE::Entry* entry)
    {
        if (not isDownloadAuthorized(entry))
        {
            abort(CoE::SDO::abort::WRITE_READ_ONLY_ACCESS);
            return ProcessingResult::FINALIZE;
        }

        beforeHooks(CoE::Access::WRITE, entry);

        uint32_t size;
        if (sdo_->transfer_type)
        {
            size = 4 - sdo_->block_size;
        }
        else
        {
            std::memcpy(&size, payload_, 4);
            payload_ += 4;
        }

        if (size != (entry->bitlen + 7u) / 8u)  // sub-byte types (BOOL/bitN) occupy 1 byte
        {
            abort(CoE::SDO::abort::DATA_TYPE_LENGTH_MISMATCH);
            return ProcessingResult::FINALIZE;
        }

        // A non-expedited initiate that does not carry the whole object is a segmented download:
        // the data arrives in Download SDO Segment Requests. Keep the message alive to receive them.
        if ((sdo_->transfer_type == 0) and ((header_->len - 10u) < size))
        {
            segmented_entry_  = entry;
            segmented_offset_ = 0;
            segmented_toggle_ = false;
            coe_->service = CoE::Service::SDO_RESPONSE;
            sdo_->command = CoE::SDO::response::DOWNLOAD;
            reply(std::move(data_));
            return ProcessingResult::FINALIZE_AND_KEEP;
        }

        std::memcpy(entry->data, payload_, size);

        coe_->service = CoE::Service::SDO_RESPONSE;
        sdo_->command = CoE::SDO::response::DOWNLOAD;
        reply(std::move(data_));

        afterHooks(CoE::Access::WRITE, entry);

        return ProcessingResult::FINALIZE;
    }

    ProcessingResult SDOMessage::downloadComplete(CoE::Object* object)
    {
        if (object->entries.empty() or sdo_->subindex >= object->entries.size()
            or object->entries.at(0).data == nullptr)
        {
            abort(CoE::SDO::abort::SUBINDEX_DOES_NOT_EXIST);
            return ProcessingResult::FINALIZE;
        }

        uint32_t msg_size;
        std::memcpy(&msg_size, payload_, 4);
        std::size_t const payload_capacity = request_size_ - 16;
        if (msg_size > payload_capacity)
        {
            abort(CoE::SDO::abort::DATA_TYPE_LENGTH_TOO_HIGH);
            return ProcessingResult::FINALIZE;
        }

        uint8_t* start_offset   = payload_ + 4;
        uint8_t* current_offset = start_offset;
        uint16_t skip_offset = object->entries.at(sdo_->subindex).bitoff / 8;

        if (sdo_->subindex == 0)
        {
            auto* entry = &object->entries.at(0);
            beforeHooks(CoE::Access::WRITE, entry);

            std::memcpy(entry->data, payload_ + 4, 1);
            current_offset += 1;

            afterHooks(CoE::Access::WRITE, entry);
        }

        uint16_t subindex = 1;
        while ((current_offset - start_offset) < msg_size)
        {
            if (subindex >= object->entries.size())
            {
                abort(CoE::SDO::abort::UNSUPPORTED_ACCESS);
                return ProcessingResult::FINALIZE;
            }

            auto* entry = &object->entries.at(subindex);
            if (not isDownloadAuthorized(entry))
            {
                abort(CoE::SDO::abort::WRITE_READ_ONLY_ACCESS);
                return ProcessingResult::FINALIZE;
            }

            uint32_t entry_size = (entry->bitlen + 7) / 8;  // sub-byte entries occupy 1 byte
            uint32_t entry_off  = entry->bitoff / 8;
            // An inconsistent layout (entry_off < skip_offset, underflow) or a read that
            // runs past the mailbox buffer must not drive an out-of-bounds read.
            std::size_t read_pos = static_cast<std::size_t>(start_offset - data_.data()) + (entry_off - skip_offset);
            if (entry_off < skip_offset or read_pos + entry_size > request_size_)
            {
                abort(CoE::SDO::abort::GENERAL_ERROR);
                return ProcessingResult::FINALIZE;
            }
            current_offset = start_offset + entry_off - skip_offset;

            beforeHooks(CoE::Access::WRITE, entry);
            std::memcpy(entry->data, current_offset, entry_size);
            current_offset += entry_size;
            subindex++;
            afterHooks(CoE::Access::WRITE, entry);
        }

        header_->len = 10;
        coe_->service = CoE::Service::SDO_RESPONSE;
        sdo_->command = CoE::SDO::response::DOWNLOAD;
        reply(std::move(data_));
        return ProcessingResult::FINALIZE;
    }


    void SDOMessage::beforeHooks(uint16_t access, CoE::Entry* entry)
    {
        for (auto callback : entry->before_access)
        {
            callback(access, entry);
        }
    }

    void SDOMessage::afterHooks(uint16_t access, CoE::Entry* entry)
    {
        for (auto callback : entry->after_access)
        {
            callback(access, entry);
        }
    }


    SDOInformationMessage::SDOInformationMessage(Mailbox* mbx, std::vector<uint8_t>&& raw_message)
        : AbstractMessage{mbx}
    {
        data_ = std::move(raw_message);
        data_.resize(std::max(data_.size(), replySize()));

        header_  = pointData<mailbox::Header>(data_.data());
        coe_     = pointData<CoE::Header>(header_);
        sdo_     = pointData<CoE::ServiceDataInfo>(coe_);
    }


    ProcessingResult SDOInformationMessage::process()
    {
        if (replySize() < (sizeof(mailbox::Header) + CoE::SDO::information::responseSize(sdo_->opcode)))
        {
            replyError(std::move(data_), mailbox::Error::SIZE_TOO_SHORT);
            return ProcessingResult::FINALIZE;
        }

        switch (sdo_->opcode)
        {
            case CoE::SDO::information::GET_OD_LIST_REQ: { return processODList();  }
            case CoE::SDO::information::GET_OD_REQ:      { return processOD();      }
            case CoE::SDO::information::GET_ED_REQ:      { return processED();      }
            default:
            {
                abort(CoE::SDO::abort::COMMAND_SPECIFIER_INVALID);
                return ProcessingResult::FINALIZE;
            }
        }
    }


    ProcessingResult SDOInformationMessage::process(std::vector<uint8_t> const&)
    {
        return ProcessingResult::NOOP;
    }


    ProcessingResult SDOInformationMessage::processODList()
    {
        using CoE::SDO::information::ListType;

        header_->len = sizeof(CoE::Header) + sizeof(CoE::ServiceDataInfo);
        sdo_->opcode = CoE::SDO::information::GET_OD_LIST_RESP;

        auto& dictionary = mailbox_->getDictionary();
        auto fillList = [&](ListType list_type, uint16_t access_check)
        {
            std::vector<uint16_t> to_reply;
            to_reply.push_back(list_type);
            for (auto const& object : dictionary)
            {
                auto const& access = object.entries.at(0).access;
                if (access & access_check)
                {
                    to_reply.push_back(object.index);
                }
            }

            // Reserve header space in every fragment.
            std::size_t const per_fragment = (replySize() - sizeof(mailbox::Header) - header_->len) / sizeof(uint16_t);
            uint16_t requiered_fragments = static_cast<uint16_t>(to_reply.size() / per_fragment);
            if (to_reply.size() % per_fragment)
            {
                requiered_fragments += 1;
            }

            std::size_t pos = 0;
            for (uint16_t fragment = 0; fragment < requiered_fragments; ++fragment)
            {
                std::vector<uint8_t> raw_reply = data_; // copy current message to save headers contexts

                auto header = pointData<mailbox::Header>(raw_reply.data());
                auto coe    = pointData<CoE::Header>(header);
                auto sdo    = pointData<CoE::ServiceDataInfo>(coe);
                auto data   = pointData<uint8_t>(sdo);

                // Update SDO info header
                sdo->fragments_left = requiered_fragments - fragment - 1;
                if (sdo->fragments_left)
                {
                    sdo->incomplete = 1;
                }

                while ((header->len + sizeof(uint16_t) <= (replySize() - sizeof(mailbox::Header))) and (pos < to_reply.size()))
                {
                    std::memcpy(data, to_reply.data() + pos, sizeof(uint16_t));
                    pos += 1;
                    data += sizeof(uint16_t);
                    header->len += sizeof(uint16_t);
                }
                reply(std::move(raw_reply));
            }
        };

        ListType list_type;
        std::memcpy(&list_type, sdo_ + 1, sizeof(ListType));
        switch (list_type)
        {
            case ListType::NUMBER:
            {
                uint16_t all_size      = static_cast<uint16_t>(dictionary.size());
                uint16_t rxpdo_size    = 0;
                uint16_t txpdo_size    = 0;
                uint16_t backup_size   = 0;
                uint16_t settings_size = 0;

                for (auto const& object : dictionary)
                {
                    auto const& access = object.entries.at(0).access;
                    if (access & CoE::Access::RxPDO)  { ++rxpdo_size;    }
                    if (access & CoE::Access::TxPDO)  { ++txpdo_size;    }
                    if (access & CoE::Access::BACKUP) { ++backup_size;   }
                    if (access & CoE::Access::SETTING){ ++settings_size; }
                }

                uint8_t* data = reinterpret_cast<uint8_t*>(sdo_ + 1) + 2;
                std::memcpy(data, &all_size,      sizeof(uint16_t)); data += sizeof(uint16_t);
                std::memcpy(data, &rxpdo_size,    sizeof(uint16_t)); data += sizeof(uint16_t);
                std::memcpy(data, &txpdo_size,    sizeof(uint16_t)); data += sizeof(uint16_t);
                std::memcpy(data, &backup_size,   sizeof(uint16_t)); data += sizeof(uint16_t);
                std::memcpy(data, &settings_size, sizeof(uint16_t)); data += sizeof(uint16_t);
                header_->len += sizeof(ListType) + sizeof(uint16_t) * 5;
                reply(std::move(data_));
                break;
            }
            case ListType::ALL:     { fillList(list_type, CoE::Access::ALL);       break; }
            case ListType::RxPDO:   { fillList(list_type, CoE::Access::RxPDO);     break; }
            case ListType::TxPDO:   { fillList(list_type, CoE::Access::TxPDO);     break; }
            case ListType::BACKUP:  { fillList(list_type, CoE::Access::BACKUP);    break; }
            case ListType::SETTINGS:{ fillList(list_type, CoE::Access::SETTING);   break; }
            default:
            {
                // TODO: unsupported access
            }
        }

        return ProcessingResult::FINALIZE;
    }

    ProcessingResult SDOInformationMessage::processOD()
    {
        header_->len = sizeof(CoE::Header) + sizeof(CoE::ServiceDataInfo);
        sdo_->opcode = CoE::SDO::information::GET_OD_RESP;

        auto desc = pointData<CoE::SDO::information::ObjectDescription>(sdo_);
        auto& dictionary = mailbox_->getDictionary();

        auto [object, entry] = findObject(dictionary, desc->index, 0);
        if ((object == nullptr) or (entry == nullptr))
        {
            abort(CoE::SDO::abort::OBJECT_DOES_NOT_EXIST);
            return ProcessingResult::FINALIZE;
        }

        desc->data_type    = entry->type;
        desc->max_subindex = object->entries.back().subindex;
        desc->object_code  = object->code;

        // Truncate the name to the remaining mailbox capacity (ETG.1000.6 5.6.3.4):
        // a long OD name on a small mailbox must not overflow the response buffer.
        auto name = pointData<char>(desc);
        std::size_t const offset = static_cast<std::size_t>(reinterpret_cast<uint8_t*>(name) - data_.data());
        std::size_t room = 0;
        if (offset < replySize())
        {
            room = replySize() - offset;
        }
        std::size_t name_len = object->name.size();
        if (name_len > room)
        {
            name_len = room;
        }
        std::memcpy(name, object->name.data(), name_len);

        header_->len += sizeof(CoE::SDO::information::ObjectDescription) + name_len;

        reply(std::move(data_));
        return ProcessingResult::FINALIZE;
    }

    ProcessingResult SDOInformationMessage::processED()
    {
        header_->len = sizeof(CoE::Header) + sizeof(CoE::ServiceDataInfo);
        sdo_->opcode = CoE::SDO::information::GET_ED_RESP;

        auto desc = pointData<CoE::SDO::information::EntryDescription>(sdo_);
        auto& dictionary = mailbox_->getDictionary();

        auto [object, entry] = findObject(dictionary, desc->index, desc->subindex);
        if ((object == nullptr) or (entry == nullptr))
        {
            abort(CoE::SDO::abort::SUBINDEX_DOES_NOT_EXIST);
            return ProcessingResult::FINALIZE;
        }

        desc->value_info = 0; // TODO: we do not support any request yet, but it is still a valid answer
        desc->bit_length = entry->bitlen;
        desc->access     = entry->access;
        desc->data_type  = entry->type;

        // Truncate the description to the remaining mailbox capacity (ETG.1000.6
        // 5.6.3.4) so a long entry description cannot overflow the response buffer.
        auto name = pointData<char>(desc);
        std::size_t const offset = static_cast<std::size_t>(reinterpret_cast<uint8_t*>(name) - data_.data());
        std::size_t room = 0;
        if (offset < replySize())
        {
            room = replySize() - offset;
        }
        std::size_t desc_len = entry->description.size();
        if (desc_len > room)
        {
            desc_len = room;
        }
        std::memcpy(name, entry->description.data(), desc_len);

        header_->len += sizeof(CoE::SDO::information::EntryDescription) + desc_len;

        reply(std::move(data_));
        return ProcessingResult::FINALIZE;
    }

    void SDOInformationMessage::abort(uint32_t code)
    {
        sdo_->opcode = CoE::SDO::information::SDO_INFO_ERROR_REQ;
        sdo_->incomplete = 0;
        sdo_->fragments_left = 0;

        header_->len = ABORT_LEN;
        auto payload = pointData<uint8_t>(sdo_);
        std::memcpy(payload, &code, sizeof(uint32_t));

        reply(std::move(data_));
    }

    MailboxErrorMessage::MailboxErrorMessage(Mailbox* mbx, std::vector<uint8_t>&& raw_message, uint16_t error)
        : AbstractMessage{mbx}
        , error_{error}
    {
        data_ = std::move(raw_message);
    }

    ProcessingResult MailboxErrorMessage::process()
    {
        replyError(std::move(data_), error_);
        return ProcessingResult::FINALIZE;
    }

    ProcessingResult MailboxErrorMessage::process(std::vector<uint8_t> const&)
    {
        return ProcessingResult::NOOP;
    }
}
