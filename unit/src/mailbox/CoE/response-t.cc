#include <gtest/gtest.h>

#include <cstring>
#include <random>

#include "mocks/ESC.h"

#include "kickcat/Mailbox.h"
#include "kickcat/CoE/mailbox/request.h"
#include "kickcat/CoE/mailbox/response.h"

using namespace kickcat;
using namespace kickcat::mailbox::response;

using ::testing::Return;
using ::testing::_;
using ::testing::Invoke;
using ::testing::InSequence;

constexpr uint16_t TEST_MAILBOX_SIZE = 256;

std::vector<uint8_t> createTestReadSDO(uint16_t index, uint8_t subindex, bool CA=false)
{
    uint32_t data;
    uint32_t data_size = sizeof(data);
    mailbox::request::SDOMessage msg{TEST_MAILBOX_SIZE, TEST_MAILBOX_SIZE, index, subindex, CA, CoE::SDO::request::UPLOAD, &data, &data_size, 1ms};

    std::vector<uint8_t> raw_message;
    raw_message.insert(raw_message.begin(), msg.data(), msg.data() + TEST_MAILBOX_SIZE);
    return raw_message;
}

std::vector<uint8_t> createTestWriteSDO(uint16_t index, uint8_t subindex, uint32_t data, bool CA=false)
{
    uint32_t data_size = sizeof(data);
    mailbox::request::SDOMessage msg{TEST_MAILBOX_SIZE, TEST_MAILBOX_SIZE, index, subindex, CA, CoE::SDO::request::DOWNLOAD, &data, &data_size, 1ms};

    std::vector<uint8_t> raw_message;
    raw_message.insert(raw_message.begin(), msg.data(), msg.data() + TEST_MAILBOX_SIZE);
    return raw_message;
}

CoE::Dictionary createTestDictionary()
{
    CoE::Dictionary dictionary;
    {
        CoE::Object object
        {
            0x1018,
            CoE::ObjectCode::ARRAY,
            "Identity Object",
            {}
        };
        CoE::addEntry<uint8_t> (object, 0, 8,  0,   CoE::Access::READ,  static_cast<CoE::DataType>(5),"Subindex 000",     0x4);
        CoE::addEntry<uint32_t>(object, 1, 32, 8,   CoE::Access::READ,  static_cast<CoE::DataType>(7),"Vendor ID",        0x6a5);
        CoE::addEntry<uint32_t>(object, 2, 32, 40,  CoE::Access::READ,  static_cast<CoE::DataType>(7),"Product code",     0xb0cad0);
        CoE::addEntry<uint32_t>(object, 3, 32, 72,  CoE::Access::READ,  static_cast<CoE::DataType>(7),"Revision number",  0x0);
        CoE::addEntry<uint32_t>(object, 4, 32, 104, CoE::Access::READ,  static_cast<CoE::DataType>(7),"Serial number",    0xcafedeca);
        CoE::addEntry<uint32_t>(object, 5, 32, 136, CoE::Access::WRITE, static_cast<CoE::DataType>(7),"Test write only",  0x0b0cad0);
        dictionary.push_back(std::move(object));
    }

    {
        CoE::Object object
        {
            0x7000,
            CoE::ObjectCode::ARRAY,
            "TEST ARRAY",
            {}
        };
        CoE::addEntry<uint8_t> (object, 0, 8,  0,   CoE::Access::READ | CoE::Access::WRITE,  static_cast<CoE::DataType>(5),"Test 0", 5);
        CoE::addEntry<uint32_t>(object, 1, 32, 8,   CoE::Access::READ | CoE::Access::WRITE,  static_cast<CoE::DataType>(7),"Test 1", 1);
        CoE::addEntry<uint32_t>(object, 2, 32, 40,  CoE::Access::READ | CoE::Access::WRITE,  static_cast<CoE::DataType>(7),"Test 2", 2);
        CoE::addEntry<uint32_t>(object, 3, 32, 72,  CoE::Access::READ | CoE::Access::WRITE,  static_cast<CoE::DataType>(7),"Test 3", 3);
        CoE::addEntry<uint32_t>(object, 4, 32, 104, CoE::Access::READ | CoE::Access::WRITE,  static_cast<CoE::DataType>(7),"Test 4", 4);
        dictionary.push_back(std::move(object));
    }

    return dictionary;
}

// Helper function to create SDO information message
std::vector<uint8_t> createTestSDOInfoMessage(uint8_t opcode, void* payload = nullptr, uint16_t payload_size = 0)
{
    std::vector<uint8_t> raw_message(TEST_MAILBOX_SIZE, 0);
    auto header = pointData<mailbox::Header>(raw_message.data());
    header->len = sizeof(CoE::Header) + payload_size;
    header->type = mailbox::Type::CoE;

    auto coe = pointData<CoE::Header>(header);
    coe->service = CoE::Service::SDO_INFORMATION;

    auto sdo = pointData<CoE::ServiceDataInfo>(coe);
    sdo->opcode = opcode;
    sdo->incomplete = 0;
    sdo->fragments_left = 0;

    if (payload and payload_size > 0)
    {
        auto data = pointData<uint8_t>(sdo);
        std::memcpy(data, payload, payload_size);
    }

    return raw_message;
}

class CoE_Response : public ::testing::Test
{
public:
    void SetUp() override
    {
        default_dict = createTestDictionary();
        mbx.enableCoE(default_dict);
    }

    MockESC esc;
    CoE::Dictionary default_dict{};  // declared before mbx so it outlives the reference
    Mailbox mbx{&esc, TEST_MAILBOX_SIZE, 1};
};

// Behavioural gate: a well-formed OD must let the SDO server serve every accessible entry
// through the real process() path without undefined behaviour. Combined with the debug asserts
// in response.cc and/or ASan, this traps any served entry that has no backing storage.
TEST_F(CoE_Response, SDO_sweep_serves_every_entry_without_ub)
{
    ASSERT_TRUE(CoE::validateDictionary(mbx.getDictionary()).empty());

    auto const& dict = mbx.getDictionary();
    for (auto const& object : dict)
    {
        for (auto const& entry : object.entries)
        {
            if (entry.access & CoE::Access::READ)
            {
                auto msg = createSDOMessage(&mbx, createTestReadSDO(object.index, entry.subindex));
                ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, msg->process())
                    << "upload object " << object.index << " subindex " << (int)entry.subindex;
                (void)mbx.readyToSend();
            }
            if (entry.access & CoE::Access::WRITE)
            {
                auto msg = createSDOMessage(&mbx, createTestWriteSDO(object.index, entry.subindex, 0));
                ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, msg->process())
                    << "download object " << object.index << " subindex " << (int)entry.subindex;
                (void)mbx.readyToSend();
            }
        }

        bool const is_complex = (object.code == CoE::ObjectCode::ARRAY) or (object.code == CoE::ObjectCode::RECORD);
        if (is_complex)
        {
            // Exercises uploadComplete(), which dereferences subindex 0 (the entry count).
            auto msg = createSDOMessage(&mbx, createTestReadSDO(object.index, 1, true));
            ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, msg->process())
                << "complete upload object " << object.index;
            (void)mbx.readyToSend();
        }
    }
}

TEST_F(CoE_Response, SDO_read_expedited_OK)
{
    std::vector<uint8_t> raw_message = createTestReadSDO(0x1018, 2);
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    ASSERT_EQ(0, response_msg->size()); // message data was transfered in mbx send queue
    auto const& msg = mbx.readyToSend();

    {
        auto header  = pointData<mailbox::Header>(msg.data());
        auto coe     = pointData<CoE::Header>(header);
        auto sdo     = pointData<CoE::ServiceData>(coe);
        auto payload = pointData<uint32_t>(sdo);

        ASSERT_EQ(CoE::Service::SDO_RESPONSE, coe->service);
        ASSERT_EQ(10, header->len);
        ASSERT_EQ(0xb0cad0, *payload);
    }
}

TEST_F(CoE_Response, SDO_read_object_ENOENT)
{
    std::vector<uint8_t> raw_message = createTestReadSDO(0x2000, 2);
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    ASSERT_EQ(0, response_msg->size()); // message data was transfered in mbx send queue
    auto const& msg = mbx.readyToSend();

    {
        auto header  = pointData<mailbox::Header>(msg.data());
        auto coe     = pointData<CoE::Header>(header);
        auto sdo     = pointData<CoE::ServiceData>(coe);
        auto payload = pointData<uint32_t>(sdo);

        ASSERT_EQ(CoE::Service::SDO_REQUEST, coe->service);
        ASSERT_EQ(10, header->len);
        ASSERT_EQ(CoE::SDO::abort::OBJECT_DOES_NOT_EXIST, *payload);
    }
}

TEST_F(CoE_Response, SDO_read_entry_ENOENT)
{
    std::vector<uint8_t> raw_message = createTestReadSDO(0x1018, 200);
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    ASSERT_EQ(0, response_msg->size()); // message data was transfered in mbx send queue
    auto const& msg = mbx.readyToSend();

    {
        auto header  = pointData<mailbox::Header>(msg.data());
        auto coe     = pointData<CoE::Header>(header);
        auto sdo     = pointData<CoE::ServiceData>(coe);
        auto payload = pointData<uint32_t>(sdo);

        ASSERT_EQ(CoE::Service::SDO_REQUEST, coe->service);
        ASSERT_EQ(10, header->len);
        ASSERT_EQ(CoE::SDO::abort::SUBINDEX_DOES_NOT_EXIST, *payload);
    }
}

TEST_F(CoE_Response, SDO_wrong_size)
{
    std::vector<uint8_t> raw_message = createTestReadSDO(0x1018, 200);
    {
        auto header  = pointData<mailbox::Header>(raw_message.data());
        header->len = 1;
    }
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    ASSERT_EQ(0, response_msg->size()); // message data was transfered in mbx send queue
    auto const& msg = mbx.readyToSend();

    {
        auto header = pointData<mailbox::Header>(msg.data());
        auto err    = pointData<mailbox::Error::ServiceData>(header);

        ASSERT_EQ(mailbox::ERR, header->type);
        ASSERT_EQ(4, header->len);
        ASSERT_EQ(0x1, err->type);
        ASSERT_EQ(mailbox::Error::SIZE_TOO_SHORT, err->detail);
    }
}

TEST_F(CoE_Response, SDO_read_CA)
{
    std::vector<uint8_t> raw_message = createTestReadSDO(0x1018, 0, true);
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    ASSERT_EQ(0, response_msg->size()); // message data was transfered in mbx send queue
    auto const& msg = mbx.readyToSend();

    {
        auto header  = pointData<mailbox::Header>(msg.data());
        auto coe     = pointData<CoE::Header>(header);
        auto sdo     = pointData<CoE::ServiceData>(coe);
        auto size    = pointData<uint32_t>(sdo);
        auto subidx  = pointData<uint8_t>(size);
        auto entry   = pointData<uint32_t>(subidx);

        ASSERT_EQ(CoE::Service::SDO_RESPONSE, coe->service);
        ASSERT_EQ(27, header->len); // 10 + 17
        ASSERT_EQ(17, *size);
        ASSERT_EQ(4,  *subidx);
        ASSERT_EQ(0x6a5,     entry[0]);
        ASSERT_EQ(0xb0cad0,  entry[1]);
        ASSERT_EQ(0,         entry[2]);
        ASSERT_EQ(0xcafedeca,entry[3]);
    }
}

TEST_F(CoE_Response, SDO_wrong_type)
{
    std::vector<uint8_t> raw_message = createTestReadSDO(0x1018, 0, true);
    auto header  = pointData<mailbox::Header>(raw_message.data());
    header->type = mailbox::Type::VoE;

    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));
    ASSERT_EQ(nullptr, response_msg);
}

TEST_F(CoE_Response, SDO_write_expedited_OK)
{
    std::vector<uint8_t> raw_message = createTestWriteSDO(0x1018, 5, 0x50ABCD05);
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    ASSERT_EQ(0, response_msg->size()); // message data was transfered in mbx send queue
    auto const& msg = mbx.readyToSend();

    {
        auto header  = pointData<mailbox::Header>(msg.data());
        auto coe     = pointData<CoE::Header>(header);
        auto sdo     = pointData<CoE::ServiceData>(coe);
        auto payload = pointData<uint32_t>(sdo);

        ASSERT_EQ(CoE::Service::SDO_RESPONSE, coe->service);
        ASSERT_EQ(10, header->len);
        ASSERT_EQ(0x50ABCD05, *payload);

        uint32_t data;
        std::memcpy(&data, mbx.getDictionary().at(0).entries.at(5).data, sizeof(uint32_t));
        ASSERT_EQ(data, 0x50ABCD05);
    }
}


TEST_F(CoE_Response, SDO_write_complete_OK)
{
    uint32_t data[4] = { 0xCAFEDECA, 0xFF00AA00, 0x12345678, 0xDEADBEEF};
    uint32_t data_size = sizeof(data);
    std::vector<uint8_t> raw_message;
    {
        mailbox::request::SDOMessage msg{TEST_MAILBOX_SIZE, TEST_MAILBOX_SIZE, 0x7000, 1, true, CoE::SDO::request::DOWNLOAD, &data, &data_size, 1ms};

        raw_message.insert(raw_message.begin(), msg.data(), msg.data() + TEST_MAILBOX_SIZE);
    }
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    ASSERT_EQ(0, response_msg->size()); // message data was transfered in mbx send queue
    auto const& msg = mbx.readyToSend();

    {
        auto header  = pointData<mailbox::Header>(msg.data());
        auto coe     = pointData<CoE::Header>(header);
        auto sdo     = pointData<CoE::ServiceData>(coe);

        ASSERT_EQ(CoE::Service::SDO_RESPONSE, coe->service);
        ASSERT_EQ(CoE::SDO::response::DOWNLOAD, sdo->command);
        ASSERT_EQ(10, header->len);

        auto const& entries = mbx.getDictionary().at(1).entries;
        ASSERT_EQ(*reinterpret_cast<uint32_t*>(entries.at(1).data), 0xCAFEDECA);
        ASSERT_EQ(*reinterpret_cast<uint32_t*>(entries.at(2).data), 0xFF00AA00);
        ASSERT_EQ(*reinterpret_cast<uint32_t*>(entries.at(3).data), 0x12345678);
        ASSERT_EQ(*reinterpret_cast<uint32_t*>(entries.at(4).data), 0xDEADBEEF);
    }
}

TEST_F(CoE_Response, SDO_read_non_expedited)
{
    // Create a dictionary entry with size > 4 bytes (8 bytes)
    CoE::Dictionary dict;
    {
        CoE::Object object
        {
            0x8000,
            CoE::ObjectCode::ARRAY,
            "Large Object",
            {}
        };
        uint64_t large_data = 0x123456789ABCDEF0;
        CoE::addEntry<uint64_t>(object, 0, 64, 0, CoE::Access::READ, static_cast<CoE::DataType>(0x001B), "Large Entry", large_data);
        dict.push_back(std::move(object));
    }
    mbx.enableCoE(dict);

    std::vector<uint8_t> raw_message = createTestReadSDO(0x8000, 0);
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    auto const& msg = mbx.readyToSend();

    {
        auto header  = pointData<mailbox::Header>(msg.data());
        auto coe     = pointData<CoE::Header>(header);
        auto sdo     = pointData<CoE::ServiceData>(coe);
        auto size    = pointData<uint32_t>(sdo);
        auto payload = pointData<uint64_t>(size);

        ASSERT_EQ(CoE::Service::SDO_RESPONSE, coe->service);
        ASSERT_EQ(CoE::SDO::response::UPLOAD, sdo->command);
        ASSERT_EQ(0, sdo->transfer_type); // non-expedited
        ASSERT_EQ(18, header->len); // 6 (header) + 4 (size) + 8 (data)
        ASSERT_EQ(8, *size);
        ASSERT_EQ(0x123456789ABCDEF0, *payload);
    }
}

TEST_F(CoE_Response, SDO_write_non_expedited)
{
    // Create a dictionary entry with size > 4 bytes (8 bytes)
    CoE::Dictionary dict;
    {
        CoE::Object object
        {
            0x8000,
            CoE::ObjectCode::ARRAY,
            "Large Object",
            {}
        };
        uint64_t large_data = 0;
        CoE::addEntry<uint64_t>(object, 0, 64, 0, CoE::Access::WRITE, static_cast<CoE::DataType>(0x001B), "Large Entry", large_data);
        dict.push_back(std::move(object));
    }
    mbx.enableCoE(dict);

    // Create a non-expedited download message
    std::vector<uint8_t> raw_message(TEST_MAILBOX_SIZE, 0);
    auto header = pointData<mailbox::Header>(raw_message.data());
    header->len = 18; // 6 (header) + 4 (size) + 8 (data)
    header->type = mailbox::Type::CoE;

    auto coe = pointData<CoE::Header>(header);
    coe->service = CoE::Service::SDO_REQUEST;

    auto sdo = pointData<CoE::ServiceData>(coe);
    sdo->command = CoE::SDO::request::DOWNLOAD;
    sdo->transfer_type = 0; // non-expedited
    sdo->index = 0x8000;
    sdo->subindex = 0;

    auto size = pointData<uint32_t>(sdo);
    *size = 8;

    auto payload = pointData<uint64_t>(size);
    *payload = 0xDEADBEEFCAFEBABE;

    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));
    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());

    auto const& msg = mbx.readyToSend();
    {
        auto resp_header = pointData<mailbox::Header>(msg.data());
        auto resp_coe = pointData<CoE::Header>(resp_header);
        auto resp_sdo = pointData<CoE::ServiceData>(resp_coe);

        ASSERT_EQ(CoE::Service::SDO_RESPONSE, resp_coe->service);
        ASSERT_EQ(CoE::SDO::response::DOWNLOAD, resp_sdo->command);

        // Verify data was written
        auto const& entries = mbx.getDictionary().at(0).entries;
        uint64_t written_data;
        std::memcpy(&written_data, entries.at(0).data, sizeof(uint64_t));
        ASSERT_EQ(0xDEADBEEFCAFEBABE, written_data);
    }
}

TEST_F(CoE_Response, SDO_read_unauthorized)
{
    // Create a write-only entry
    CoE::Dictionary dict;
    {
        CoE::Object object
        {
            0x9000,
            CoE::ObjectCode::ARRAY,
            "Write Only Object",
            {}
        };
        CoE::addEntry<uint32_t>(object, 0, 32, 0, CoE::Access::WRITE, static_cast<CoE::DataType>(7), "Write Only", 0);
        dict.push_back(std::move(object));
    }
    mbx.enableCoE(dict);

    std::vector<uint8_t> raw_message = createTestReadSDO(0x9000, 0);
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    auto const& msg = mbx.readyToSend();

    {
        auto header  = pointData<mailbox::Header>(msg.data());
        auto coe     = pointData<CoE::Header>(header);
        auto sdo     = pointData<CoE::ServiceData>(coe);
        auto payload = pointData<uint32_t>(sdo);

        ASSERT_EQ(CoE::Service::SDO_REQUEST, coe->service);
        ASSERT_EQ(CoE::SDO::request::ABORT, sdo->command);
        ASSERT_EQ(CoE::SDO::abort::READ_WRITE_ONLY_ACCESS, *payload);
    }
}

TEST_F(CoE_Response, SDO_write_unauthorized)
{
    std::vector<uint8_t> raw_message = createTestWriteSDO(0x1018, 1, 0x12345678);
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    auto const& msg = mbx.readyToSend();

    {
        auto header  = pointData<mailbox::Header>(msg.data());
        auto coe     = pointData<CoE::Header>(header);
        auto sdo     = pointData<CoE::ServiceData>(coe);
        auto payload = pointData<uint32_t>(sdo);

        ASSERT_EQ(CoE::Service::SDO_REQUEST, coe->service);
        ASSERT_EQ(CoE::SDO::request::ABORT, sdo->command);
        ASSERT_EQ(CoE::SDO::abort::WRITE_READ_ONLY_ACCESS, *payload);
    }
}

TEST_F(CoE_Response, SDO_CA_subindex_too_high)
{
    std::vector<uint8_t> raw_message = createTestReadSDO(0x1018, 2, true);
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    auto const& msg = mbx.readyToSend();

    {
        auto header  = pointData<mailbox::Header>(msg.data());
        auto coe     = pointData<CoE::Header>(header);
        auto sdo     = pointData<CoE::ServiceData>(coe);
        auto payload = pointData<uint32_t>(sdo);

        ASSERT_EQ(CoE::Service::SDO_REQUEST, coe->service);
        ASSERT_EQ(CoE::SDO::request::ABORT, sdo->command);
        ASSERT_EQ(CoE::SDO::abort::UNSUPPORTED_ACCESS, *payload);
    }
}

TEST_F(CoE_Response, SDO_write_size_mismatch)
{
    std::vector<uint8_t> raw_message = createTestWriteSDO(0x7000, 1, 0x12345678);
    // Modify the size to be wrong (should be 4, but set to 2)
    {
        auto header = pointData<mailbox::Header>(raw_message.data());
        auto coe = pointData<CoE::Header>(header);
        auto sdo = pointData<CoE::ServiceData>(coe);
        sdo->block_size = 2; // This makes size = 4 - 2 = 2, but entry expects 4
    }
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    auto const& msg = mbx.readyToSend();

    {
        auto header  = pointData<mailbox::Header>(msg.data());
        auto coe     = pointData<CoE::Header>(header);
        auto sdo     = pointData<CoE::ServiceData>(coe);
        auto payload = pointData<uint32_t>(sdo);

        ASSERT_EQ(CoE::Service::SDO_REQUEST, coe->service);
        ASSERT_EQ(CoE::SDO::request::ABORT, sdo->command);
        ASSERT_EQ(CoE::SDO::abort::DATA_TYPE_LENGTH_MISMATCH, *payload);
    }
}

TEST_F(CoE_Response, SDO_read_CA_unauthorized_entry)
{
    // Create object with mix of read and write-only entries
    CoE::Dictionary dict;
    {
        CoE::Object object
        {
            0xA000,
            CoE::ObjectCode::ARRAY,
            "Mixed Access Object",
            {}
        };
        CoE::addEntry<uint8_t>(object, 0, 8, 0, CoE::Access::READ | CoE::Access::WRITE, static_cast<CoE::DataType>(5), "Subindex 0", 5);
        CoE::addEntry<uint32_t>(object, 1, 32, 8, CoE::Access::READ, static_cast<CoE::DataType>(7), "Read Only", 0x12345678);
        CoE::addEntry<uint32_t>(object, 2, 32, 40, CoE::Access::WRITE, static_cast<CoE::DataType>(7), "Write Only", 0);
        dict.push_back(std::move(object));
    }
    mbx.enableCoE(dict);

    std::vector<uint8_t> raw_message = createTestReadSDO(0xA000, 0, true);
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    auto const& msg = mbx.readyToSend();

    {
        auto header  = pointData<mailbox::Header>(msg.data());
        auto coe     = pointData<CoE::Header>(header);
        auto sdo     = pointData<CoE::ServiceData>(coe);
        auto payload = pointData<uint32_t>(sdo);

        // Should abort because entry 2 is write-only
        ASSERT_EQ(CoE::Service::SDO_REQUEST, coe->service);
        ASSERT_EQ(CoE::SDO::request::ABORT, sdo->command);
        ASSERT_EQ(CoE::SDO::abort::READ_WRITE_ONLY_ACCESS, *payload);
    }
}

TEST_F(CoE_Response, SDO_write_CA_unauthorized_entry)
{
    // Create object with mix of read and write-only entries
    CoE::Dictionary dict;
    {
        CoE::Object object
        {
            0xB000,
            CoE::ObjectCode::ARRAY,
            "Mixed Access Object",
            {}
        };
        CoE::addEntry<uint8_t>(object, 0, 8, 0, CoE::Access::READ | CoE::Access::WRITE, static_cast<CoE::DataType>(5), "Subindex 0", 5);
        CoE::addEntry<uint32_t>(object, 1, 32, 8, CoE::Access::READ, static_cast<CoE::DataType>(7), "Read Only", 0x12345678);
        CoE::addEntry<uint32_t>(object, 2, 32, 40, CoE::Access::WRITE, static_cast<CoE::DataType>(7), "Write Only", 0);
        dict.push_back(std::move(object));
    }
    mbx.enableCoE(dict);

    uint32_t data[3] = {5, 0x11111111, 0x22222222};
    uint32_t data_size = sizeof(data);
    std::vector<uint8_t> raw_message;
    {
        mailbox::request::SDOMessage msg{TEST_MAILBOX_SIZE, TEST_MAILBOX_SIZE, 0xB000, 0, true, CoE::SDO::request::DOWNLOAD, &data, &data_size, 1ms};
        raw_message.insert(raw_message.begin(), msg.data(), msg.data() + TEST_MAILBOX_SIZE);
    }
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    auto const& msg = mbx.readyToSend();

    {
        auto header  = pointData<mailbox::Header>(msg.data());
        auto coe     = pointData<CoE::Header>(header);
        auto sdo     = pointData<CoE::ServiceData>(coe);
        auto payload = pointData<uint32_t>(sdo);

        // Should abort because entry 1 is read-only
        ASSERT_EQ(CoE::Service::SDO_REQUEST, coe->service);
        ASSERT_EQ(CoE::SDO::request::ABORT, sdo->command);
        ASSERT_EQ(CoE::SDO::abort::WRITE_READ_ONLY_ACCESS, *payload);
    }
}

TEST_F(CoE_Response, SDO_write_CA_subindex_0)
{
    uint32_t data[4] = {5, 0x11111111, 0x22222222, 0x33333333};
    uint32_t data_size = sizeof(data);
    std::vector<uint8_t> raw_message;
    {
        mailbox::request::SDOMessage msg{TEST_MAILBOX_SIZE, TEST_MAILBOX_SIZE, 0x7000, 0, true, CoE::SDO::request::DOWNLOAD, &data, &data_size, 1ms};
        raw_message.insert(raw_message.begin(), msg.data(), msg.data() + TEST_MAILBOX_SIZE);
    }
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    auto const& msg = mbx.readyToSend();

    {
        auto header  = pointData<mailbox::Header>(msg.data());
        auto coe     = pointData<CoE::Header>(header);
        auto sdo     = pointData<CoE::ServiceData>(coe);

        ASSERT_EQ(CoE::Service::SDO_RESPONSE, coe->service);
        ASSERT_EQ(CoE::SDO::response::DOWNLOAD, sdo->command);

        // Verify subindex 0 was written
        auto const& entries = mbx.getDictionary().at(1).entries;
        ASSERT_EQ(5, *reinterpret_cast<uint8_t*>(entries.at(0).data));
    }
}

TEST_F(CoE_Response, SDO_info_OD_list_number)
{
    std::vector<uint8_t> raw_message = createTestSDOInfoMessage(CoE::SDO::information::GET_OD_LIST_REQ);
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_NE(nullptr, response_msg);
    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    auto const& msg = mbx.readyToSend();

    {
        auto header = pointData<mailbox::Header>(msg.data());
        auto coe = pointData<CoE::Header>(header);
        auto sdo = pointData<CoE::ServiceDataInfo>(coe);
        auto list_type = pointData<CoE::SDO::information::ListType>(sdo);
        auto data = pointData<uint16_t>(list_type);

        ASSERT_EQ(CoE::Service::SDO_INFORMATION, coe->service);
        ASSERT_EQ(CoE::SDO::information::GET_OD_LIST_RESP, sdo->opcode);
        ASSERT_EQ(CoE::SDO::information::ListType::NUMBER, *list_type);
        ASSERT_EQ(2, data[0]); // all_size
        ASSERT_EQ(0, data[1]); // rxpdo_size
        ASSERT_EQ(0, data[2]); // txpdo_size
        ASSERT_EQ(0, data[3]); // backup_size
        ASSERT_EQ(0, data[4]); // settings_size
    }
}

TEST_F(CoE_Response, SDO_info_OD_list_all)
{
    CoE::SDO::information::ListType list_type = CoE::SDO::information::ListType::ALL;
    std::vector<uint8_t> raw_message = createTestSDOInfoMessage(CoE::SDO::information::GET_OD_LIST_REQ, &list_type, sizeof(list_type));
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_NE(nullptr, response_msg);
    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    auto const& msg = mbx.readyToSend();

    {
        auto header = pointData<mailbox::Header>(msg.data());
        auto coe = pointData<CoE::Header>(header);
        auto sdo = pointData<CoE::ServiceDataInfo>(coe);
        auto resp_list_type = pointData<CoE::SDO::information::ListType>(sdo);
        auto data = pointData<uint16_t>(resp_list_type);

        ASSERT_EQ(CoE::Service::SDO_INFORMATION, coe->service);
        ASSERT_EQ(CoE::SDO::information::GET_OD_LIST_RESP, sdo->opcode);
        ASSERT_EQ(CoE::SDO::information::ListType::ALL, *resp_list_type);
        // Should contain both object indices
        ASSERT_EQ(0x1018, data[0]);
        ASSERT_EQ(0x7000, data[1]);
    }
}

TEST_F(CoE_Response, SDO_info_OD_req)
{
    uint16_t index = 0x1018;
    std::vector<uint8_t> raw_message = createTestSDOInfoMessage(CoE::SDO::information::GET_OD_REQ, &index, sizeof(index));
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_NE(nullptr, response_msg);
    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    auto const& msg = mbx.readyToSend();

    {
        auto header = pointData<mailbox::Header>(msg.data());
        auto coe = pointData<CoE::Header>(header);
        auto sdo = pointData<CoE::ServiceDataInfo>(coe);
        auto desc = pointData<CoE::SDO::information::ObjectDescription>(sdo);

        ASSERT_EQ(CoE::Service::SDO_INFORMATION, coe->service);
        ASSERT_EQ(CoE::SDO::information::GET_OD_RESP, sdo->opcode);
        ASSERT_EQ(0x1018, desc->index);
        ASSERT_EQ(CoE::ObjectCode::ARRAY, desc->object_code);
        ASSERT_EQ(5, desc->max_subindex);
    }
}

TEST_F(CoE_Response, SDO_info_OD_req_not_found)
{
    uint16_t index = 0x9999;
    std::vector<uint8_t> raw_message = createTestSDOInfoMessage(CoE::SDO::information::GET_OD_REQ, &index, sizeof(index));
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_NE(nullptr, response_msg);
    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    auto const& msg = mbx.readyToSend();

    {
        auto header = pointData<mailbox::Header>(msg.data());
        auto coe = pointData<CoE::Header>(header);
        auto sdo = pointData<CoE::ServiceDataInfo>(coe);
        auto payload = pointData<uint32_t>(sdo);

        ASSERT_EQ(CoE::Service::SDO_INFORMATION, coe->service);
        ASSERT_EQ(CoE::SDO::information::SDO_INFO_ERROR_REQ, sdo->opcode);
        ASSERT_EQ(CoE::SDO::abort::OBJECT_DOES_NOT_EXIST, *payload);
    }
}

TEST_F(CoE_Response, SDO_info_ED_req)
{
    CoE::SDO::information::EntryDescriptionRequest req;
    req.index = 0x1018;
    req.subindex = 2;
    std::vector<uint8_t> raw_message = createTestSDOInfoMessage(CoE::SDO::information::GET_ED_REQ, &req, sizeof(req));
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_NE(nullptr, response_msg);
    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    auto const& msg = mbx.readyToSend();

    {
        auto header = pointData<mailbox::Header>(msg.data());
        auto coe = pointData<CoE::Header>(header);
        auto sdo = pointData<CoE::ServiceDataInfo>(coe);
        auto desc = pointData<CoE::SDO::information::EntryDescription>(sdo);

        ASSERT_EQ(CoE::Service::SDO_INFORMATION, coe->service);
        ASSERT_EQ(CoE::SDO::information::GET_ED_RESP, sdo->opcode);
        ASSERT_EQ(0x1018, desc->index);
        ASSERT_EQ(2, desc->subindex);
        ASSERT_EQ(32, desc->bit_length);
        ASSERT_EQ(CoE::Access::READ, desc->access);
    }
}

TEST_F(CoE_Response, SDO_info_ED_req_not_found)
{
    CoE::SDO::information::EntryDescriptionRequest req;
    req.index = 0x1018;
    req.subindex = 99;
    std::vector<uint8_t> raw_message = createTestSDOInfoMessage(CoE::SDO::information::GET_ED_REQ, &req, sizeof(req));
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_NE(nullptr, response_msg);
    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    auto const& msg = mbx.readyToSend();

    {
        auto header = pointData<mailbox::Header>(msg.data());
        auto coe = pointData<CoE::Header>(header);
        auto sdo = pointData<CoE::ServiceDataInfo>(coe);
        auto payload = pointData<uint32_t>(sdo);

        ASSERT_EQ(CoE::Service::SDO_INFORMATION, coe->service);
        ASSERT_EQ(CoE::SDO::information::SDO_INFO_ERROR_REQ, sdo->opcode);
        ASSERT_EQ(CoE::SDO::abort::SUBINDEX_DOES_NOT_EXIST, *payload);
    }
}

TEST_F(CoE_Response, SDO_info_invalid_opcode)
{
    std::vector<uint8_t> raw_message = createTestSDOInfoMessage(0xFF); // Invalid opcode
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_NE(nullptr, response_msg);
    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    auto const& msg = mbx.readyToSend();

    {
        auto header = pointData<mailbox::Header>(msg.data());
        auto coe = pointData<CoE::Header>(header);
        auto sdo = pointData<CoE::ServiceDataInfo>(coe);
        auto payload = pointData<uint32_t>(sdo);

        ASSERT_EQ(CoE::Service::SDO_INFORMATION, coe->service);
        ASSERT_EQ(CoE::SDO::information::SDO_INFO_ERROR_REQ, sdo->opcode);
        ASSERT_EQ(CoE::SDO::abort::COMMAND_SPECIFIER_INVALID, *payload);
    }
}

TEST_F(CoE_Response, createSDOMessage_emergency)
{
    std::vector<uint8_t> raw_message(TEST_MAILBOX_SIZE, 0);
    auto header = pointData<mailbox::Header>(raw_message.data());
    header->type = mailbox::Type::CoE;
    auto coe = pointData<CoE::Header>(header);
    coe->service = CoE::Service::EMERGENCY;

    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));
    ASSERT_EQ(nullptr, response_msg);
}

TEST_F(CoE_Response, createSDOMessage_SDO_response)
{
    std::vector<uint8_t> raw_message(TEST_MAILBOX_SIZE, 0);
    auto header = pointData<mailbox::Header>(raw_message.data());
    header->type = mailbox::Type::CoE;
    auto coe = pointData<CoE::Header>(header);
    coe->service = CoE::Service::SDO_RESPONSE;

    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));
    ASSERT_EQ(nullptr, response_msg);
}

TEST_F(CoE_Response, createSDOMessage_invalid_service)
{
    std::vector<uint8_t> raw_message(TEST_MAILBOX_SIZE, 0);
    auto header = pointData<mailbox::Header>(raw_message.data());
    header->type = mailbox::Type::CoE;
    auto coe = pointData<CoE::Header>(header);
    coe->service = 0x0F; // Invalid service (max value for 4-bit field, not in enum)

    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));
    ASSERT_NE(nullptr, response_msg);
    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());

    auto const& msg = mbx.readyToSend();
    {
        auto resp_header = pointData<mailbox::Header>(msg.data());
        auto err = pointData<mailbox::Error::ServiceData>(resp_header);

        ASSERT_EQ(mailbox::ERR, resp_header->type);
        ASSERT_EQ(mailbox::Error::INVALID_HEADER, err->detail);
    }
}

// ETG.1000.6 Table 109 transition 6: a command specifier above 3 is not a client service (4 is the
// server's own abort, 5..7 are reserved), so the slave answers with a mailbox error. The check comes
// before the object lookup, so the answer does not depend on the dictionary.
TEST_F(CoE_Response, SDO_command_specifier_above_three_is_an_invalid_header)
{
    for (uint8_t command : {0x04, 0x05, 0x06, 0x07})
    {
        std::vector<uint8_t> raw_message = createTestReadSDO(0x1018, 2);
        {
            auto sdo = pointData<CoE::ServiceData>(
                pointData<CoE::Header>(pointData<mailbox::Header>(raw_message.data())));
            sdo->command = command;
        }
        auto response_msg = createSDOMessage(&mbx, std::move(raw_message));
        ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process()) << "command " << int(command);

        auto const& msg = mbx.readyToSend();
        auto resp_header = pointData<mailbox::Header>(msg.data());
        ASSERT_EQ(mailbox::ERR, resp_header->type) << "command " << int(command);
        ASSERT_EQ(mailbox::Error::INVALID_HEADER,
                  pointData<mailbox::Error::ServiceData>(resp_header)->detail) << "command " << int(command);
    }
}

// ETG.1000.6 Table 109 transitions 12 and 18: a segment request with no transfer in progress is out
// of sequence and is answered with an SDO abort.
TEST_F(CoE_Response, SDO_segment_with_no_transfer_in_progress_aborts)
{
    for (uint8_t command : {CoE::SDO::request::DOWNLOAD_SEGMENTED, CoE::SDO::request::UPLOAD_SEGMENTED})
    {
        std::vector<uint8_t> raw_message = createTestReadSDO(0x1018, 2);
        {
            auto sdo = pointData<CoE::ServiceData>(
                pointData<CoE::Header>(pointData<mailbox::Header>(raw_message.data())));
            sdo->command = command;
        }
        auto response_msg = createSDOMessage(&mbx, std::move(raw_message));
        ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process()) << "command " << int(command);

        auto const& msg = mbx.readyToSend();
        auto coe     = pointData<CoE::Header>(pointData<mailbox::Header>(msg.data()));
        auto sdo     = pointData<CoE::ServiceData>(coe);
        auto payload = pointData<uint32_t>(sdo);
        ASSERT_EQ(CoE::SDO::request::ABORT, sdo->command) << "command " << int(command);
        ASSERT_EQ(CoE::SDO::abort::COMMAND_SPECIFIER_INVALID, *payload) << "command " << int(command);
    }
}

TEST_F(CoE_Response, SDO_process_with_raw_message)
{
    std::vector<uint8_t> raw_message = createTestReadSDO(0x1018, 2);
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    std::vector<uint8_t> dummy_message(TEST_MAILBOX_SIZE, 0);
    ASSERT_EQ(mailbox::ProcessingResult::NOOP, response_msg->process(dummy_message));
}

TEST_F(CoE_Response, SDO_info_process_with_raw_message)
{
    std::vector<uint8_t> raw_message = createTestSDOInfoMessage(CoE::SDO::information::GET_OD_LIST_REQ);
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    std::vector<uint8_t> dummy_message(TEST_MAILBOX_SIZE, 0);
    ASSERT_EQ(mailbox::ProcessingResult::NOOP, response_msg->process(dummy_message));
}

TEST_F(CoE_Response, SDO_info_OD_list_rxpdo)
{
    CoE::SDO::information::ListType list_type = CoE::SDO::information::ListType::RxPDO;
    std::vector<uint8_t> raw_message = createTestSDOInfoMessage(CoE::SDO::information::GET_OD_LIST_REQ, &list_type, sizeof(list_type));
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_NE(nullptr, response_msg);
    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    auto const& msg = mbx.readyToSend();

    {
        auto header = pointData<mailbox::Header>(msg.data());
        auto coe = pointData<CoE::Header>(header);
        auto sdo = pointData<CoE::ServiceDataInfo>(coe);
        auto resp_list_type = pointData<CoE::SDO::information::ListType>(sdo);

        ASSERT_EQ(CoE::Service::SDO_INFORMATION, coe->service);
        ASSERT_EQ(CoE::SDO::information::GET_OD_LIST_RESP, sdo->opcode);
        ASSERT_EQ(CoE::SDO::information::ListType::RxPDO, *resp_list_type);
        // Should be empty since no objects have RxPDO access
    }
}

TEST_F(CoE_Response, SDO_info_OD_list_txpdo)
{
    CoE::SDO::information::ListType list_type = CoE::SDO::information::ListType::TxPDO;
    std::vector<uint8_t> raw_message = createTestSDOInfoMessage(CoE::SDO::information::GET_OD_LIST_REQ, &list_type, sizeof(list_type));
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_NE(nullptr, response_msg);
    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    auto const& msg = mbx.readyToSend();

    {
        auto header = pointData<mailbox::Header>(msg.data());
        auto coe = pointData<CoE::Header>(header);
        auto sdo = pointData<CoE::ServiceDataInfo>(coe);
        auto resp_list_type = pointData<CoE::SDO::information::ListType>(sdo);

        ASSERT_EQ(CoE::Service::SDO_INFORMATION, coe->service);
        ASSERT_EQ(CoE::SDO::information::GET_OD_LIST_RESP, sdo->opcode);
        ASSERT_EQ(CoE::SDO::information::ListType::TxPDO, *resp_list_type);
        // Should be empty since no objects have TxPDO access
    }
}

TEST_F(CoE_Response, SDO_info_OD_list_backup)
{
    CoE::SDO::information::ListType list_type = CoE::SDO::information::ListType::BACKUP;
    std::vector<uint8_t> raw_message = createTestSDOInfoMessage(CoE::SDO::information::GET_OD_LIST_REQ, &list_type, sizeof(list_type));
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_NE(nullptr, response_msg);
    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    auto const& msg = mbx.readyToSend();

    {
        auto header = pointData<mailbox::Header>(msg.data());
        auto coe = pointData<CoE::Header>(header);
        auto sdo = pointData<CoE::ServiceDataInfo>(coe);
        auto resp_list_type = pointData<CoE::SDO::information::ListType>(sdo);

        ASSERT_EQ(CoE::Service::SDO_INFORMATION, coe->service);
        ASSERT_EQ(CoE::SDO::information::GET_OD_LIST_RESP, sdo->opcode);
        ASSERT_EQ(CoE::SDO::information::ListType::BACKUP, *resp_list_type);
        // Should be empty since no objects have BACKUP access
    }
}

TEST_F(CoE_Response, SDO_info_OD_list_settings)
{
    CoE::SDO::information::ListType list_type = CoE::SDO::information::ListType::SETTINGS;
    std::vector<uint8_t> raw_message = createTestSDOInfoMessage(CoE::SDO::information::GET_OD_LIST_REQ, &list_type, sizeof(list_type));
    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));

    ASSERT_NE(nullptr, response_msg);
    ASSERT_EQ(mailbox::ProcessingResult::FINALIZE, response_msg->process());
    auto const& msg = mbx.readyToSend();

    {
        auto header = pointData<mailbox::Header>(msg.data());
        auto coe = pointData<CoE::Header>(header);
        auto sdo = pointData<CoE::ServiceDataInfo>(coe);
        auto resp_list_type = pointData<CoE::SDO::information::ListType>(sdo);

        ASSERT_EQ(CoE::Service::SDO_INFORMATION, coe->service);
        ASSERT_EQ(CoE::SDO::information::GET_OD_LIST_RESP, sdo->opcode);
        ASSERT_EQ(CoE::SDO::information::ListType::SETTINGS, *resp_list_type);
        // Should be empty since no objects have SETTINGS access
    }
}

TEST_F(CoE_Response, createSDOMessage_txpdo)
{
    std::vector<uint8_t> raw_message(TEST_MAILBOX_SIZE, 0);
    auto header = pointData<mailbox::Header>(raw_message.data());
    header->type = mailbox::Type::CoE;
    auto coe = pointData<CoE::Header>(header);
    coe->service = CoE::Service::TxPDO;

    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));
    ASSERT_EQ(nullptr, response_msg);
}

TEST_F(CoE_Response, createSDOMessage_rxpdo)
{
    std::vector<uint8_t> raw_message(TEST_MAILBOX_SIZE, 0);
    auto header = pointData<mailbox::Header>(raw_message.data());
    header->type = mailbox::Type::CoE;
    auto coe = pointData<CoE::Header>(header);
    coe->service = CoE::Service::RxPDO;

    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));
    ASSERT_EQ(nullptr, response_msg);
}

TEST_F(CoE_Response, createSDOMessage_txpdo_remote_request)
{
    std::vector<uint8_t> raw_message(TEST_MAILBOX_SIZE, 0);
    auto header = pointData<mailbox::Header>(raw_message.data());
    header->type = mailbox::Type::CoE;
    auto coe = pointData<CoE::Header>(header);
    coe->service = CoE::Service::TxPDO_REMOTE_REQUEST;

    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));
    ASSERT_EQ(nullptr, response_msg);
}

TEST_F(CoE_Response, createSDOMessage_rxpdo_remote_request)
{
    std::vector<uint8_t> raw_message(TEST_MAILBOX_SIZE, 0);
    auto header = pointData<mailbox::Header>(raw_message.data());
    header->type = mailbox::Type::CoE;
    auto coe = pointData<CoE::Header>(header);
    coe->service = CoE::Service::RxPDO_REMOTE_REQUEST;

    auto response_msg = createSDOMessage(&mbx, std::move(raw_message));
    ASSERT_EQ(nullptr, response_msg);
}


// Self-coherency: the slave's segmented-upload sender and the master's segmented-upload receiver
// must agree end to end. A small mailbox forces a multi-segment transfer of a random blob.
TEST(CoE_Roundtrip, sdo_segmented_upload_master_slave)
{
    constexpr uint16_t MBX = 32;

    std::mt19937 rng{0xB10B5EEDu};
    uint8_t blob[50];
    for (auto& byte : blob) { byte = static_cast<uint8_t>(rng()); }

    CoE::Dictionary dict;
    {
        CoE::Object object{0x2000, CoE::ObjectCode::VAR, "Big blob", {}};
        object.entries.emplace_back(0, static_cast<uint16_t>(sizeof(blob) * 8), 0,
                                    CoE::Access::READ, CoE::DataType::OCTET_STRING, "blob");
        object.entries.back().data = std::malloc(sizeof(blob));
        std::memcpy(object.entries.back().data, blob, sizeof(blob));
        dict.push_back(std::move(object));
    }

    Mailbox slave{MBX, 1};
    slave.enableCoE(dict);

    mailbox::request::Mailbox master;
    master.recv_size = MBX;
    master.send_size = MBX;

    uint8_t received[sizeof(blob)] = {0};
    uint32_t received_size = sizeof(received);
    master.createSDO(0x2000, 0, false, CoE::SDO::request::UPLOAD, received, &received_size);

    auto msg = master.send();
    int guard = 0;
    while ((msg->status() == mailbox::request::MessageStatus::RUNNING) and (guard++ < 32))
    {
        std::vector<uint8_t> request(msg->data(), msg->data() + msg->size());
        uint16_t const address = static_cast<uint16_t>(1000 + guard);
        pointData<mailbox::Header>(request.data())->address = address;
        std::vector<uint8_t> reply = slave.processRequest(std::move(request));
        ASSERT_FALSE(reply.empty());
        ASSERT_EQ(address, pointData<mailbox::Header>(reply.data())->address);
        master.receive(reply.data());
        if (msg->status() != mailbox::request::MessageStatus::RUNNING)
        {
            break;
        }
        msg = master.send();
    }

    ASSERT_EQ(mailbox::request::MessageStatus::SUCCESS, msg->status());
    ASSERT_EQ(sizeof(blob), received_size);
    ASSERT_EQ(0, std::memcmp(received, blob, sizeof(blob)));
}

// A truncated segment request arriving mid-transfer must be rejected without touching memory past
// the received buffer (ASan gates this in CI).
TEST(CoE_Roundtrip, sdo_segmented_upload_survives_truncated_segment_request)
{
    constexpr uint16_t MBX = 32;

    CoE::Dictionary dict;
    {
        CoE::Object object{0x2000, CoE::ObjectCode::VAR, "Big blob", {}};
        object.entries.emplace_back(0, 50 * 8, 0, CoE::Access::READ, CoE::DataType::OCTET_STRING, "blob");
        object.entries.back().data = std::calloc(50, 1);
        dict.push_back(std::move(object));
    }

    Mailbox slave{MBX, 1};
    slave.enableCoE(dict);

    mailbox::request::Mailbox master;
    master.recv_size = MBX;
    master.send_size = MBX;

    uint8_t received[50] = {0};
    uint32_t received_size = sizeof(received);
    master.createSDO(0x2000, 0, false, CoE::SDO::request::UPLOAD, received, &received_size);

    // Initiate the upload so the slave keeps a segmented transfer alive...
    auto msg = master.send();
    std::vector<uint8_t> initiate(msg->data(), msg->data() + msg->size());
    std::vector<uint8_t> reply = slave.processRequest(std::move(initiate));
    ASSERT_FALSE(reply.empty());

    // ...then hand it every truncation of the follow-up segment request. Replies are queued, so a
    // given call may pop an earlier one; every answer produced must still be a well-formed message.
    master.receive(reply.data());
    auto segment = master.send();
    for (std::size_t size = 0; size <= segment->size(); ++size)
    {
        std::vector<uint8_t> truncated(segment->data(), segment->data() + size);
        std::vector<uint8_t> answer = slave.processRequest(std::move(truncated));
        if (not answer.empty())
        {
            EXPECT_GE(answer.size(), sizeof(mailbox::Header)) << "size " << size;
        }
    }
}

// Mirror of the upload coherency check: the master's segmented-download sender and the slave's
// segmented-download receiver must agree end to end.
TEST(CoE_Roundtrip, sdo_segmented_download_master_slave)
{
    constexpr uint16_t MBX = 32;

    std::mt19937 rng{0xD0117EA1u};
    uint8_t blob[50];
    for (auto& byte : blob) { byte = static_cast<uint8_t>(rng()); }

    CoE::Dictionary dict;
    {
        CoE::Object object{0x3000, CoE::ObjectCode::VAR, "Writable blob", {}};
        object.entries.emplace_back(0, static_cast<uint16_t>(sizeof(blob) * 8), 0,
                                    CoE::Access::WRITE, CoE::DataType::OCTET_STRING, "blob");
        object.entries.back().data = std::malloc(sizeof(blob));
        std::memset(object.entries.back().data, 0, sizeof(blob));
        dict.push_back(std::move(object));
    }

    Mailbox slave{MBX, 1};
    slave.enableCoE(dict);

    mailbox::request::Mailbox master;
    master.recv_size = MBX;
    master.send_size = MBX;

    uint32_t source_size = sizeof(blob);
    master.createSDO(0x3000, 0, false, CoE::SDO::request::DOWNLOAD, blob, &source_size);

    auto msg = master.send();
    int guard = 0;
    while ((msg->status() == mailbox::request::MessageStatus::RUNNING) and (guard++ < 32))
    {
        std::vector<uint8_t> request(msg->data(), msg->data() + msg->size());
        uint16_t const address = static_cast<uint16_t>(1000 + guard);
        pointData<mailbox::Header>(request.data())->address = address;
        std::vector<uint8_t> reply = slave.processRequest(std::move(request));
        ASSERT_FALSE(reply.empty());
        ASSERT_EQ(address, pointData<mailbox::Header>(reply.data())->address);
        master.receive(reply.data());
        if (msg->status() != mailbox::request::MessageStatus::RUNNING)
        {
            break;
        }
        msg = master.send();
    }

    ASSERT_EQ(mailbox::request::MessageStatus::SUCCESS, msg->status());

    auto [object, entry] = CoE::findObject(slave.getDictionary(), 0x3000, 0);
    ASSERT_NE(entry, nullptr);
    ASSERT_EQ(0, std::memcmp(entry->data, blob, sizeof(blob)));
}

// The client gives up a segmented upload that does not fit its buffer: the Abort SDO Transfer request
// it sends ends the transfer on the slave, which serves the next request.
TEST(CoE_Roundtrip, sdo_segmented_upload_client_buffer_too_small_then_next_request)
{
    constexpr uint16_t MBX = 32;

    std::mt19937 rng{0xAB0471EDu};
    uint8_t blob[50];
    for (auto& byte : blob) { byte = static_cast<uint8_t>(rng()); }

    CoE::Dictionary dict;
    {
        CoE::Object object{0x2000, CoE::ObjectCode::VAR, "Big blob", {}};
        object.entries.emplace_back(0, static_cast<uint16_t>(sizeof(blob) * 8), 0,
                                    CoE::Access::READ, CoE::DataType::OCTET_STRING, "blob");
        object.entries.back().data = std::malloc(sizeof(blob));
        std::memcpy(object.entries.back().data, blob, sizeof(blob));
        dict.push_back(std::move(object));
    }

    Mailbox slave{MBX, 1};
    slave.enableCoE(dict);

    mailbox::request::Mailbox master;
    master.recv_size = MBX;
    master.send_size = MBX;

    auto exchange = [&](std::shared_ptr<mailbox::request::AbstractMessage> const& msg)
    {
        int guard = 0;
        while ((msg->status() == mailbox::request::MessageStatus::RUNNING) and (guard++ < 32))
        {
            auto to_write = master.send();
            if (to_write == nullptr)
            {
                break;
            }
            std::vector<uint8_t> request(to_write->data(), to_write->data() + to_write->size());
            std::vector<uint8_t> reply = slave.processRequest(std::move(request));
            if (not reply.empty())
            {
                master.receive(reply.data());
            }
        }
    };

    uint8_t too_small[20] = {0};
    uint32_t too_small_size = sizeof(too_small);
    auto msg = master.createSDO(0x2000, 0, false, CoE::SDO::request::UPLOAD, too_small, &too_small_size);
    exchange(msg);
    ASSERT_EQ(mailbox::request::MessageStatus::COE_CLIENT_BUFFER_TOO_SMALL, msg->status());

    uint8_t received[sizeof(blob)] = {0};
    uint32_t received_size = sizeof(received);
    msg = master.createSDO(0x2000, 0, false, CoE::SDO::request::UPLOAD, received, &received_size);
    exchange(msg);
    ASSERT_EQ(mailbox::request::MessageStatus::SUCCESS, msg->status());
    ASSERT_EQ(sizeof(blob), received_size);
    ASSERT_EQ(0, std::memcmp(received, blob, sizeof(blob)));
}
