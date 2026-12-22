#include <algorithm>
#include <exception>

#include "AbstractESC.h"
#include "debug.h"
#include "CoE/mailbox/request.h"
#include "CoE/mailbox/response.h"
#include "FoE/mailbox/request.h"
#include "FoE/mailbox/response.h"
#include "Error.h"
#include "Mailbox.h"
#include "protocol.h"

namespace kickcat::mailbox
{
    uint8_t nextCounter(uint8_t& counter)
    {
        counter++;
        if (counter > 7)
        {
            counter = 1;
        }
        return counter;
    }
}

namespace kickcat::mailbox::request
{
    uint8_t Mailbox::nextCounter()
    {
        return mailbox::nextCounter(counter);
    }


    void Mailbox::generateSMConfig(SyncManager::Register SM[2])
    {
        // 0 is mailbox out, 1 is mailbox in - cf. default EtherCAT configuration if slave support a mailbox
        // NOTE: mailbox out -> master to slave - mailbox in -> slave to master
        SM[0].start_address = recv_offset;
        SM[0].length        = recv_size;
        SM[0].control       = 0x26; // 1 buffer - write access - PDI IRQ ON
        SM[0].status        = 0x00; // RO register
        SM[0].activate      = 0x01; // Sync Manager enable
        SM[0].pdi_control   = 0x00; // RO register
        SM[1].start_address = send_offset;
        SM[1].length        = send_size;
        SM[1].control       = 0x22; // 1 buffer - read access - PDI IRQ ON
        SM[1].status        = 0x00; // RO register
        SM[1].activate      = 0x01; // Sync Manager enable
        SM[1].pdi_control   = 0x00; // RO register
    }


    std::shared_ptr<AbstractMessage> Mailbox::createSDO(uint16_t index, uint8_t subindex, bool CA, uint8_t request, void* data, uint32_t* data_size, nanoseconds timeout)
    {
        if (recv_size == 0)
        {
            THROW_ERROR("This mailbox is inactive");
        }
        auto sdo = std::make_shared<SDOMessage>(recv_size, send_size, index, subindex, CA, request, data, data_size, timeout);
        sdo->setCounter(nextCounter());
        to_send.push(sdo);
        return sdo;
    }


    std::shared_ptr<GatewayMessage> Mailbox::createGatewayMessage(uint8_t const* raw_message, int32_t raw_message_size, uint16_t gateway_index, nanoseconds timeout)
    {
        if (raw_message_size < static_cast<int32_t>(sizeof(mailbox::Header)))
        {
            gateway_error("Message too small (%d bytes, gateway_index=%u)\n", raw_message_size, gateway_index);
            return nullptr;
        }
        if (raw_message_size > recv_size)
        {
            gateway_error("Message size is bigger than mailbox size (gateway_index=%u)\n", gateway_index);
            return nullptr;
        }
        auto const* header = pointData<mailbox::Header>(raw_message);
        int32_t declared_size = static_cast<int32_t>(sizeof(mailbox::Header)) + header->len;
        if (declared_size > raw_message_size)
        {
            gateway_error("Message header length (%u) exceeds received bytes (%d) (gateway_index=%u)\n",
                header->len, raw_message_size, gateway_index);
            return nullptr;
        }
        auto msg = std::make_shared<GatewayMessage>(recv_size, send_size, raw_message, gateway_index, timeout);
        msg->setCounter(nextCounter());
        to_send.push(msg);
        return msg;
    }


    std::shared_ptr<AbstractMessage> Mailbox::createSDOInfoGetODList(CoE::SDO::information::ListType type, void* data, uint32_t* data_size, nanoseconds timeout)
    {
        if (recv_size == 0)
        {
            THROW_ERROR("This mailbox is inactive");
        }

        uint32_t request_payload_size = sizeof(type);
        std::memcpy(data, &type, request_payload_size);

        auto sdo = std::make_shared<SDOInformationMessage>(recv_size, send_size, CoE::SDO::information::GET_OD_LIST_REQ, data, data_size, request_payload_size, timeout);
        sdo->setCounter(nextCounter());
        to_send.push(sdo);
        return sdo;
    }


    std::shared_ptr<AbstractMessage> Mailbox::createSDOInfoGetOD(uint16_t index, void* data, uint32_t* data_size, nanoseconds timeout)
    {
        if (recv_size == 0)
        {
            THROW_ERROR("This mailbox is inactive");
        }

        uint32_t request_payload_size = sizeof(index);
        std::memcpy(data, &index, request_payload_size);
        auto sdo = std::make_shared<SDOInformationMessage>(recv_size, send_size, CoE::SDO::information::GET_OD_REQ, data, data_size, request_payload_size, timeout);
        sdo->setCounter(nextCounter());
        to_send.push(sdo);
        return sdo;
    }




    std::shared_ptr<AbstractMessage> Mailbox::createSDOInfoGetED(uint16_t index, uint8_t subindex, uint8_t value_info,
                                                                 void* data, uint32_t* data_size, nanoseconds timeout)
    {
        if (recv_size == 0)
        {
            THROW_ERROR("This mailbox is inactive");
        }

        std::memcpy(data, &index, sizeof(index));
        std::memcpy(static_cast<uint8_t*>(data) + sizeof(index), &subindex, sizeof(subindex));
        std::memcpy(static_cast<uint8_t*>(data) + sizeof(index) + sizeof(subindex), &value_info, sizeof(value_info));
        uint32_t request_payload_size = sizeof(index) + sizeof(subindex) + sizeof(value_info);
        auto sdo = std::make_shared<SDOInformationMessage>(recv_size, send_size, CoE::SDO::information::GET_ED_REQ, data, data_size, request_payload_size, timeout);
        sdo->setCounter(nextCounter());
        to_send.push(sdo);
        return sdo;
    }


    std::shared_ptr<FoEMessage> Mailbox::createFoERead(std::string const& name, uint32_t password, nanoseconds timeout)
    {
        if (recv_size == 0)
        {
            THROW_ERROR("This mailbox is inactive");
        }
        auto foe = std::make_shared<FoEMessage>(recv_size, send_size, FoE::opcode::READ, name, password,
                                                std::vector<uint8_t>{}, timeout);
        foe->setCounter(nextCounter());
        to_send.push(foe);
        return foe;
    }


    std::shared_ptr<FoEMessage> Mailbox::createFoEWrite(std::string const& name, uint32_t password,
                                                        std::vector<uint8_t> file, nanoseconds timeout)
    {
        if (recv_size == 0)
        {
            THROW_ERROR("This mailbox is inactive");
        }
        auto foe = std::make_shared<FoEMessage>(recv_size, send_size, FoE::opcode::WRITE, name, password,
                                                std::move(file), timeout);
        foe->setCounter(nextCounter());
        to_send.push(foe);
        return foe;
    }


    std::shared_ptr<AbstractMessage> Mailbox::send(nanoseconds current_time)
    {
        auto expired = [&](auto const& message)
        {
            return (message->status(current_time) == MessageStatus::TIMEDOUT);
        };
        to_process.erase(std::remove_if(to_process.begin(), to_process.end(), expired), to_process.end());

        while (not to_send.empty())
        {
            auto message = to_send.front();
            to_send.pop();
            if (expired(message))
            {
                continue;
            }
            message->sent();

            // add message to processing queue if needed
            if (message->status() == MessageStatus::RUNNING)
            {
                to_process.push_back(message);
            }
            return message;
        }
        return nullptr;
    }


    bool Mailbox::receive(uint8_t const* raw_message, nanoseconds current_time)
    {
        // remove timedout messages
        to_process.erase(std::remove_if(to_process.begin(), to_process.end(),
            [&](auto message)
            {
                return (message->status(current_time) == MessageStatus::TIMEDOUT);
            }
        ), to_process.end());

        for (auto it = to_process.begin(); it != to_process.end(); ++it)
        {
            ProcessingResult state = (*it)->process(raw_message);
            switch (state)
            {
                case ProcessingResult::NOOP:
                {
                    continue;
                }
                case ProcessingResult::CONTINUE:
                {
                    (*it)->setCounter(nextCounter());
                    to_send.push(*it);
                    it = to_process.erase(it);
                    return true;
                }
                case ProcessingResult::FINALIZE:
                {
                    it = to_process.erase(it);
                    return true;
                }
                case ProcessingResult::FINALIZE_AND_KEEP:
                {
                    return true;
                }
                default: { }
            }
        }

        return false;
    }


    AbstractMessage::AbstractMessage(uint16_t mbx_recv_size, uint16_t mbx_send_size, nanoseconds timeout)
        : send_size_{mbx_send_size}
        , timeout_{timeout}
        , timeout_duration_{timeout}
    {
        // A slave may advertise a mailbox protocol yet a zero (or sub-header) mailbox
        // size in its SII (seen in the wild, e.g. Beckhoff AMP8805-A000). The buffer
        // must still hold a header, otherwise data() is null and the writes below
        // dereference it.
        data_.resize(std::max<std::size_t>(mbx_recv_size, sizeof(mailbox::Header)));
        header_ = reinterpret_cast<mailbox::Header*>(data_.data());
        header_->address  = 0;            // Default: local processing address
        status_ = MessageStatus::RUNNING; // Default mode is running to send the msg on the bus

        if (timeout_ != 0ns)
        {
            timeout_ += now();
        }
    }


    void AbstractMessage::rearmTimeout(nanoseconds current_time)
    {
        if ((status_ == MessageStatus::RUNNING) and (timeout_duration_ != 0ns))
        {
            timeout_ = current_time + timeout_duration_;
        }
    }


    uint32_t AbstractMessage::status(nanoseconds current_time)
    {
        if (status_ == MessageStatus::RUNNING)
        {
            if ((timeout_ != 0ns) and (current_time > timeout_))
            {
                status_ = MessageStatus::TIMEDOUT;
            }
        }
        return status_;
    }


    GatewayMessage::GatewayMessage(uint16_t mbx_recv_size, uint16_t mbx_send_size, uint8_t const* raw_message, uint16_t gateway_index, nanoseconds timeout)
        : AbstractMessage(mbx_recv_size, mbx_send_size, timeout)
    {
        auto const* header = pointData<mailbox::Header>(raw_message);

        // Copy raw message in internal data field
        int32_t size = sizeof(mailbox::Header) + header->len;
        if (size > static_cast<int32_t>(data_.size()))
        {
            size = static_cast<int32_t>(data_.size());
        }
        std::memcpy(data_.data(), raw_message, size);

        // Store gateway index to associate the reply with the request
        gateway_index_ = gateway_index;

        // Switch address field with gateway index and identifier
        address_ = header_->address;
        header_->address = mailbox::GATEWAY_MESSAGE_MASK | gateway_index;
    }


    // send size 0: this message is already complete, no bus reply is processed for it.
    GatewayMessage::GatewayMessage(std::vector<uint8_t>&& reply, uint16_t gateway_index)
        : AbstractMessage(static_cast<uint16_t>(reply.size()), 0, 0ms)
    {
        // SDO response preserves header->address, so no mask-tag + process() round-trip is needed.
        data_          = std::move(reply);
        header_        = reinterpret_cast<mailbox::Header*>(data_.data());
        address_       = header_->address;
        gateway_index_ = gateway_index;
        status_        = MessageStatus::SUCCESS;
    }


    ProcessingResult GatewayMessage::process(uint8_t const* received)
    {
        auto const* header = pointData<mailbox::Header>(received);

        // Check if the message is associated to our gateway request
        uint16_t const tag = mailbox::GATEWAY_MESSAGE_MASK | gateway_index_;
        if (header->address != tag)
        {
            return ProcessingResult::NOOP;
        }

        // It is a reply to this request: store the result and set back the address field
        int32_t size = header->len + sizeof(mailbox::Header);
        if (size > static_cast<int32_t>(send_size_))
        {
            // oversized reply: drop rather than over-read 'received' (the message then times out)
            gateway_error("Reply for gateway index %u claims %d bytes, exceeds send mailbox size %u; dropping it\n",
                gateway_index_, size, send_size_);
            return ProcessingResult::NOOP;
        }
        if (header_->address == tag)
        {
            data_.clear(); // first reply: it replaces the request
        }
        std::size_t const offset = data_.size();
        data_.insert(data_.end(), received, received + size);
        header_ = pointData<mailbox::Header>(data_.data() + offset);
        header_->address = address_;

        // An SDO information list may take several messages
        auto const* coe = pointData<CoE::Header>(header_);
        if ((header_->type == mailbox::Type::CoE) and (header_->len >= sizeof(CoE::Header) + sizeof(CoE::ServiceDataInfo))
            and (coe->service == CoE::Service::SDO_INFORMATION) and (pointData<CoE::ServiceDataInfo>(coe)->fragments_left > 0))
        {
            rearmTimeout();
            return ProcessingResult::FINALIZE_AND_KEEP;
        }

        status_ = MessageStatus::SUCCESS;
        return ProcessingResult::FINALIZE;
    }
}


namespace kickcat::mailbox::response
{
    Mailbox::Mailbox(AbstractESC* esc, uint16_t max_allocated_ram_by_msg, uint16_t max_msgs)
        : esc_{esc}
        , max_allocated_ram_by_msg_{max_allocated_ram_by_msg}
        , max_msgs_{max_msgs}
        , reply_size_{max_allocated_ram_by_msg}
    {
    }

    Mailbox::Mailbox(uint16_t max_allocated_ram_by_msg, uint16_t max_msgs)
        : Mailbox(nullptr, max_allocated_ram_by_msg, max_msgs)
    {
    }


    int32_t Mailbox::configure()
    {
        try
        {
            auto [indexIn, mailboxIn]   = esc_->findSm(SM_CONTROL_MODE_MAILBOX | SM_CONTROL_DIRECTION_READ);
            auto [indexOut, mailboxOut] = esc_->findSm(SM_CONTROL_MODE_MAILBOX | SM_CONTROL_DIRECTION_WRITE);

            // The master selects these lengths; each must hold an expedited SDO.
            constexpr uint16_t MIN_SIZE = sizeof(mailbox::Header) + sizeof(CoE::Header) + sizeof(CoE::ServiceData) + 4;
            for (uint16_t length : {mailboxIn.length, mailboxOut.length})
            {
                if ((length < MIN_SIZE) or (length > max_allocated_ram_by_msg_))
                {
                    return -EOVERFLOW;
                }
            }

            mbx_in_  = SYNC_MANAGER_MBX_IN(indexIn, mailboxIn.start_address, mailboxIn.length);
            mbx_out_ = SYNC_MANAGER_MBX_OUT(indexOut, mailboxOut.start_address, mailboxOut.length);
            reply_size_ = mailboxIn.length;
        }
        catch (std::exception const& e)
        {
            return -EAGAIN;
        }

        return 0;
    }

    bool Mailbox::isConfigOk()
    {
        if (mbx_in_.type == SyncManager::Unused  or mbx_out_.type == SyncManager::Unused)
        {
            return false;
        }

        bool valid = true;
        for (auto& sm : {mbx_in_, mbx_out_})
        {
            valid &= esc_->isSmValid(sm);
        }
        return valid;
    }

    void Mailbox::activate(bool is_activated)
    {
        if (not is_activated)
        {
            // The mailbox handler stops (ETG.1000.6 ESM, STOP_MBX_HANDLER): pending services are over, e.g. an FoE
            // transfer interrupted by a state change is closed as failed
            to_process_.clear();
            to_send_ = {};
        }

        if (mbx_in_.type != SyncManager::Unused and mbx_out_.type != SyncManager::Unused )
        {
            esc_->setSmActivate({mbx_in_, mbx_out_}, is_activated);
        }
    }


    void Mailbox::receive()
    {
        SyncManager::Register sync;
        esc_->read(addressSM(mbx_out_.index), &sync, sizeof(SyncManager::Register));
        if (not (sync.status & SM_STATUS_MAILBOX))
        {
            return;
        }

        std::vector<uint8_t> raw_message;
        raw_message.resize(mbx_out_.length);
        int32_t read_bytes = esc_->read(mbx_out_.start_address, raw_message.data(), mbx_out_.length);
        if (read_bytes != mbx_out_.length)
        {
            return;
        }

        handleMessage(std::move(raw_message));
    }


    void Mailbox::handleMessage(std::vector<uint8_t>&& raw_message)
    {
        // The buffer is sized by the mailbox SyncManager (or by the gateway request) while len
        // comes from the wire: handlers below locate their payload from len, so an incoherent pair
        // must be rejected here rather than dereferenced.
        if (raw_message.size() < sizeof(mailbox::Header))
        {
            // replyError zero-pads up to the error reply, so an answer is still possible.
            replyError(std::move(raw_message), mailbox::Error::SIZE_TOO_SHORT);
            return;
        }

        auto const* header = pointData<mailbox::Header>(raw_message.data());
        if ((sizeof(mailbox::Header) + header->len) > raw_message.size())
        {
            replyError(std::move(raw_message), mailbox::Error::INVALID_SIZE);
            return;
        }

        for (auto it = to_process_.begin(); it != to_process_.end(); ++it)
        {
            ProcessingResult state = (*it)->process(raw_message);
            switch (state)
            {
                case ProcessingResult::NOOP:
                {
                    continue;
                }
                case ProcessingResult::CONTINUE:
                case ProcessingResult::FINALIZE_AND_KEEP:
                {
                    return;
                }
                case ProcessingResult::FINALIZE:
                {
                    it = to_process_.erase(it);
                    return;
                }
                default: { }
            }
        }

        if (to_process_.size() >= max_msgs_)
        {
            // Queue is full and no one process it: drop the message
            replyError(std::move(raw_message), mailbox::Error::NO_MORE_MEMORY);
            return;
        }

        // No message handle it: let's try to build a new one
        for (auto& factory : factories_)
        {
            auto msg = factory(this, std::move(raw_message));
            if (msg != nullptr)
            {
                to_process_.push_back(msg);
                return;
            }
        }

        // Nothing can be done with this message
        replyError(std::move(raw_message), mailbox::Error::UNSUPPORTED_PROTOCOL);
    }


    void Mailbox::process()
    {
        for (auto it = to_process_.begin(); it != to_process_.end(); ++it)
        {
            ProcessingResult state = (*it)->process();
            switch (state)
            {
                case ProcessingResult::NOOP:
                {
                    continue;
                }
                case ProcessingResult::CONTINUE:
                case ProcessingResult::FINALIZE_AND_KEEP:
                {
                    return;
                }
                case ProcessingResult::FINALIZE:
                {
                    it = to_process_.erase(it);
                    return;
                }
                default: { }
            }
        }
    }

    std::vector<uint8_t> Mailbox::popReply()
    {
        if (to_send_.empty())
        {
            return {};
        }

        auto msg = std::move(to_send_.front());
        to_send_.pop();
        return msg;
    }


    std::vector<uint8_t> Mailbox::processRequest(std::vector<uint8_t>&& raw_message)
    {
        handleMessage(std::move(raw_message));
        process();
        return popReply();
    }


    std::shared_ptr<mailbox::request::GatewayMessage> Mailbox::serveGatewayRequest(
        uint8_t const* raw_message, int32_t raw_message_size, uint16_t gateway_index)
    {
        if (raw_message_size < static_cast<int32_t>(sizeof(mailbox::Header)))
        {
            gateway_error("Request too small (%d bytes, gateway_index=%u)\n", raw_message_size, gateway_index);
            return nullptr;
        }

        // As for a slave: the address carries the gateway index, and every reply gives it back.
        std::vector<uint8_t> request(raw_message, raw_message + raw_message_size);
        auto* header = pointData<mailbox::Header>(request.data());
        uint16_t const address = header->address;
        uint16_t const tag     = mailbox::GATEWAY_MESSAGE_MASK | gateway_index;
        header->address = tag;

        // The handler built for this request takes the reply size: limit it to what a gateway frame carries.
        constexpr std::size_t GATEWAY_FRAME_CAPACITY = ETH_MTU_SIZE - sizeof(EthercatHeader);
        std::size_t const configured_size = reply_size_;
        reply_size_ = std::min(reply_size_, GATEWAY_FRAME_CAPACITY);
        handleMessage(std::move(request));
        reply_size_ = configured_size;
        process();

        std::vector<uint8_t> replies;
        for (auto reply = popReply(); not reply.empty(); reply = popReply())
        {
            auto* reply_header = pointData<mailbox::Header>(reply.data());
            if (reply_header->address != tag)
            {
                continue; // left by a previous request
            }
            reply_header->address = address;

            // The handlers answer in a buffer of the reply size: send only what the reply uses.
            std::size_t const used = sizeof(mailbox::Header) + reply_header->len;
            replies.insert(replies.end(), reply.begin(), reply.begin() + used);
        }

        if (replies.empty())
        {
            gateway_error("Dictionary produced no reply (gateway_index=%u)\n", gateway_index);
            return nullptr;
        }
        return std::make_shared<mailbox::request::GatewayMessage>(std::move(replies), gateway_index);
    }


    void Mailbox::send()
    {
        SyncManager::Register sync;
        esc_->read(addressSM(mbx_in_.index), &sync, sizeof(SyncManager::Register));

        // Save last fetched message for repeat procedure
        if (sync.status & SM_STATUS_IRQ_READ)
        {
            repeat_ = last_sent_;

            // reset IRQ by writing to the buffer
            uint8_t dummy = 0;
            esc_->write(mbx_in_.start_address, &dummy, 1);
        }

        // Repeat procedure handling
        if ((sync.activate & SM_ACTIVATE_REPEAT_REQ) != (sync.pdi_control & SM_ACTIVATE_REPEAT_REQ))
        {
            // Write the last sent message - we need to reset the SM to empty it if full
            if (sync.status & SM_STATUS_MAILBOX)
            {
                esc_->deactivateSm(mbx_in_);
                esc_->activateSm(mbx_in_);
            }
            esc_->write(mbx_in_.start_address, repeat_.data(), repeat_.size());

            // Ack the repeat requested
            uint8_t ack = sync.activate & SM_ACTIVATE_REPEAT_REQ;
            esc_->write(addressSM(mbx_in_.index) + 7, &ack, sizeof(uint8_t));

            // We just fill the mailbox: do not continue for now
            return;
        }

        if (sync.status & SM_STATUS_MAILBOX)
        {
            // Mailbox is full
            return;
        }

        if (to_send_.empty())
        {
            return;
        }

        auto& msg = to_send_.front();
        int32_t written_bytes = esc_->write(mbx_in_.start_address, msg.data(), msg.size());
        if (written_bytes > 0)
        {
            last_sent_ = std::move(msg);
            to_send_.pop();
        }
    }

    void Mailbox::enableCoE(CoE::Dictionary& dictionary)
    {
        dictionary_ = &dictionary;
        factories_.push_back(&createSDOMessage);
    }

    void Mailbox::enableFoE(FoE::AbstractStorage& storage)
    {
        storage_ = &storage;
        factories_.push_back(&createFoEMessage);
    }

    void Mailbox::replyError(std::vector<uint8_t>&& raw_message, uint16_t code)
    {
        constexpr size_t required = sizeof(mailbox::Header) + sizeof(mailbox::Error::ServiceData);
        if (raw_message.size() < required)
        {
            raw_message.resize(required, 0);
        }
        auto* header = pointData<mailbox::Header>(raw_message.data());
        auto* err    = pointData<mailbox::Error::ServiceData>(header);

        header->type = mailbox::ERR;
        header->len  = sizeof(mailbox::Error::ServiceData);
        err->type    = 0x1;
        err->detail  = code;

        enqueue(std::move(raw_message));
    }

    void Mailbox::enqueue(std::vector<uint8_t>&& message)
    {
        if (esc_ != nullptr)
        {
            // The ESC marks the mailbox full only after its last byte is written.
            message.resize(reply_size_, 0);
        }
        // Each reply is a new mailbox service: its counter is the slave one (ETG.1000.4, 0 is reserved)
        pointData<mailbox::Header>(message.data())->count = mailbox::nextCounter(counter_) & 0x7;
        to_send_.push(std::move(message));
    }

    AbstractMessage::AbstractMessage(Mailbox* mbx)
        : mailbox_{mbx}
        , reply_size_{mbx->replySize()}
    {

    }

    void AbstractMessage::reply(std::vector<uint8_t>&& reply)
    {
        mailbox_->enqueue(std::move(reply));
    }

    void AbstractMessage::replyError(std::vector<uint8_t>&& raw_message, uint16_t code)
    {
        mailbox_->replyError(std::move(raw_message), code);
    }
}
