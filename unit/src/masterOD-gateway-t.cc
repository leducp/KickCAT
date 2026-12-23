#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "mocks/Link.h"
#include "mocks/Sockets.h"

#include "kickcat/Bus.h"
#include "kickcat/Gateway.h"
#include "kickcat/Mailbox.h"
#include "kickcat/MasterOD.h"
#include "kickcat/CoE/mailbox/request.h"

using namespace kickcat;
using ::testing::_;

constexpr uint16_t MBX_SIZE = 256;

static MasterIdentity testIdentity()
{
    MasterIdentity id;
    id.device_type   = 0x12345678;
    id.vendor_id     = 0xAABBCCDD;
    id.product_code  = 0x11223344;
    id.revision      = 0x00000001;
    id.serial_number = 0xDEADBEEF;
    return id;
}


class MasterGatewayTest : public testing::Test
{
public:
    void SetUp() override
    {
        MasterOD od(testIdentity());
        dict_ = od.createDictionary();
        mbx.enableCoE(dict_);
        bus.setMasterMailbox(&mbx);
    }

    std::shared_ptr<MockLink> link{std::make_shared<MockLink>()};
    CoE::Dictionary dict_{};  // declared before mbx so it outlives the reference
    mailbox::response::Mailbox mbx{MBX_SIZE};
    Bus bus{link};
};


TEST_F(MasterGatewayTest, address_zero_reads_master_identity)
{
    // SDO upload 0x1018:01 (Vendor ID) with the default mailbox header address == 0 targets the master OD.
    uint32_t data{0};
    uint32_t data_size = sizeof(data);
    mailbox::request::SDOMessage sdo_msg{MBX_SIZE, MBX_SIZE, 0x1018, 1, false, CoE::SDO::request::UPLOAD, &data, &data_size, 1ms};
    ASSERT_EQ(0u, sdo_msg.address());

    auto gw_msg = bus.addGatewayMessage(sdo_msg.data(), static_cast<int32_t>(sdo_msg.size()), 42);
    ASSERT_NE(nullptr, gw_msg);
    EXPECT_EQ(42u, gw_msg->gatewayIndex());
    EXPECT_EQ(mailbox::request::MessageStatus::SUCCESS, gw_msg->status());

    auto const* reply_header = pointData<mailbox::Header>(gw_msg->data());
    auto const* coe          = pointData<CoE::Header>(reply_header);
    auto const* sdo          = pointData<CoE::ServiceData>(coe);
    auto const* payload      = pointData<uint32_t>(sdo);

    EXPECT_EQ(mailbox::Type::CoE,         reply_header->type);
    EXPECT_EQ(0u,                         reply_header->address); // SDO response preserves the request's address field
    EXPECT_EQ(CoE::Service::SDO_RESPONSE, coe->service);
    EXPECT_EQ(CoE::SDO::response::UPLOAD, sdo->command);
    EXPECT_EQ(testIdentity().vendor_id,   *payload);
}


TEST_F(MasterGatewayTest, malformed_tiny_request_returns_nullptr)
{
    // Regression: the size guard in Bus::addGatewayMessage must reject requests smaller than a
    // mailbox header without dereferencing them (no OOB read).
    uint8_t tiny[3] = {0};
    EXPECT_EQ(nullptr, bus.addGatewayMessage(tiny, sizeof(tiny), 1));
    EXPECT_EQ(nullptr, bus.addGatewayMessage(tiny, 0, 1));
    EXPECT_EQ(nullptr, bus.addGatewayMessage(tiny, -1, 1));
}


// A client picks `size` and `len` independently, so the pair is never trusted to be coherent.
static std::vector<uint8_t> createRawRequest(std::size_t size, uint16_t len, uint16_t service)
{
    std::vector<uint8_t> raw(size, 0);
    auto* header = reinterpret_cast<mailbox::Header*>(raw.data());
    header->len     = len;
    header->address = 0; // master OD
    header->type    = mailbox::Type::CoE;

    if (size >= (sizeof(mailbox::Header) + sizeof(CoE::Header)))
    {
        pointData<CoE::Header>(header)->service = service;
    }
    return raw;
}


static uint16_t mailboxErrorDetail(uint8_t const* reply)
{
    auto const* header = reinterpret_cast<mailbox::Header const*>(reply);
    EXPECT_EQ(mailbox::ERR, header->type);
    return pointData<mailbox::Error::ServiceData>(header)->detail;
}


TEST_F(MasterGatewayTest, header_only_request_reports_size_too_short)
{
    // A bare mailbox header is the smallest request the gateway accepts.
    auto raw = createRawRequest(sizeof(mailbox::Header), 0, CoE::Service::SDO_REQUEST);

    auto gw_msg = bus.addGatewayMessage(raw.data(), static_cast<int32_t>(raw.size()), 3);
    ASSERT_NE(nullptr, gw_msg);
    EXPECT_EQ(mailbox::request::MessageStatus::SUCCESS, gw_msg->status());
    EXPECT_EQ(mailbox::Error::SIZE_TOO_SHORT, mailboxErrorDetail(gw_msg->data()));
}


TEST_F(MasterGatewayTest, announced_len_beyond_received_bytes_reports_invalid_size)
{
    // header->len locates every payload field, so it must not exceed the bytes received.
    auto raw = createRawRequest(sizeof(mailbox::Header) + sizeof(CoE::Header), 100, CoE::Service::SDO_REQUEST);

    auto gw_msg = bus.addGatewayMessage(raw.data(), static_cast<int32_t>(raw.size()), 4);
    ASSERT_NE(nullptr, gw_msg);
    EXPECT_EQ(mailbox::request::MessageStatus::SUCCESS, gw_msg->status());
    EXPECT_EQ(mailbox::Error::INVALID_SIZE, mailboxErrorDetail(gw_msg->data()));
}


TEST_F(MasterGatewayTest, truncated_sdo_request_reports_size_too_short)
{
    // Coherent header/len pair, still too short for the announced service.
    auto raw = createRawRequest(sizeof(mailbox::Header) + sizeof(CoE::Header),
                                sizeof(CoE::Header), CoE::Service::SDO_REQUEST);

    auto gw_msg = bus.addGatewayMessage(raw.data(), static_cast<int32_t>(raw.size()), 5);
    ASSERT_NE(nullptr, gw_msg);
    EXPECT_EQ(mailbox::Error::SIZE_TOO_SHORT, mailboxErrorDetail(gw_msg->data()));
}


TEST_F(MasterGatewayTest, truncated_sdo_information_request_reports_size_too_short)
{
    // Same for SDO information, whose opcode sits further into the payload.
    auto raw = createRawRequest(sizeof(mailbox::Header) + sizeof(CoE::Header),
                                sizeof(CoE::Header), CoE::Service::SDO_INFORMATION);

    auto gw_msg = bus.addGatewayMessage(raw.data(), static_cast<int32_t>(raw.size()), 6);
    ASSERT_NE(nullptr, gw_msg);
    EXPECT_EQ(mailbox::Error::SIZE_TOO_SHORT, mailboxErrorDetail(gw_msg->data()));
}


TEST_F(MasterGatewayTest, every_truncation_of_a_valid_request_is_handled)
{
    // Truncating a well-formed request at any offset yields a clean rejection or an error reply,
    // never an out-of-bounds access (ASan gates this in CI).
    uint32_t data{0};
    uint32_t data_size = sizeof(data);
    mailbox::request::SDOMessage sdo_msg{MBX_SIZE, MBX_SIZE, 0x1018, 1, false, CoE::SDO::request::UPLOAD, &data, &data_size, 1ms};

    for (std::size_t size = 0; size <= sdo_msg.size(); ++size)
    {
        std::vector<uint8_t> raw(sdo_msg.data(), sdo_msg.data() + size);
        auto gw_msg = bus.addGatewayMessage(raw.data(), static_cast<int32_t>(size), 8);
        if (gw_msg != nullptr)
        {
            EXPECT_EQ(mailbox::request::MessageStatus::SUCCESS, gw_msg->status()) << "size " << size;
        }
    }
}


TEST_F(MasterGatewayTest, unknown_slave_address_still_returns_nullptr_when_master_mailbox_set)
{
    // Regression: installing a master mailbox must not reroute slave-addressed requests to it.
    // Unknown slave addresses continue to fall through to the "no slave on the bus" error path.
    uint32_t data{0};
    uint32_t data_size = sizeof(data);
    mailbox::request::SDOMessage sdo_msg{MBX_SIZE, MBX_SIZE, 0x1018, 1, false, CoE::SDO::request::UPLOAD, &data, &data_size, 1ms};
    sdo_msg.setAddress(0x1234);

    EXPECT_EQ(nullptr, bus.addGatewayMessage(sdo_msg.data(), static_cast<int32_t>(sdo_msg.size()), 1));
}


TEST_F(MasterGatewayTest, address_zero_unknown_object_returns_sdo_abort)
{
    // Unknown object must come back as an SDO abort, not as nullptr: the master mailbox owns
    // the error reply and the gateway path must deliver it to the client.
    uint32_t data{0};
    uint32_t data_size = sizeof(data);
    mailbox::request::SDOMessage sdo_msg{MBX_SIZE, MBX_SIZE, 0x9999, 0, false, CoE::SDO::request::UPLOAD, &data, &data_size, 1ms};

    auto gw_msg = bus.addGatewayMessage(sdo_msg.data(), static_cast<int32_t>(sdo_msg.size()), 7);
    ASSERT_NE(nullptr, gw_msg);
    EXPECT_EQ(mailbox::request::MessageStatus::SUCCESS, gw_msg->status());

    auto const* coe = pointData<CoE::Header>(pointData<mailbox::Header>(gw_msg->data()));
    auto const* sdo = pointData<CoE::ServiceData>(coe);
    auto const* payload = pointData<uint32_t>(sdo);

    EXPECT_EQ(CoE::Service::SDO_REQUEST,                 coe->service);
    EXPECT_EQ(CoE::SDO::request::ABORT,                  sdo->command);
    EXPECT_EQ(CoE::SDO::abort::OBJECT_DOES_NOT_EXIST,    *payload);
}


TEST(MasterGatewayNoMailbox, address_zero_without_master_mailbox_returns_nullptr)
{
    // Regression: with no master mailbox registered, the legacy "not implemented" error path is kept.
    auto link = std::make_shared<MockLink>();
    Bus bus{link};

    uint32_t data{0};
    uint32_t data_size = sizeof(data);
    mailbox::request::SDOMessage sdo_msg{MBX_SIZE, MBX_SIZE, 0x1018, 1, false, CoE::SDO::request::UPLOAD, &data, &data_size, 1ms};

    EXPECT_EQ(nullptr, bus.addGatewayMessage(sdo_msg.data(), static_cast<int32_t>(sdo_msg.size()), 1));
}


TEST(MasterGatewayNoMailbox, unknown_slave_address_still_returns_nullptr)
{
    // Regression: unknown slave addresses return nullptr regardless of master mailbox state.
    auto link = std::make_shared<MockLink>();
    Bus bus{link};

    uint32_t data{0};
    uint32_t data_size = sizeof(data);
    mailbox::request::SDOMessage sdo_msg{MBX_SIZE, MBX_SIZE, 0x1018, 1, false, CoE::SDO::request::UPLOAD, &data, &data_size, 1ms};
    sdo_msg.setAddress(0x1234);

    EXPECT_EQ(nullptr, bus.addGatewayMessage(sdo_msg.data(), static_cast<int32_t>(sdo_msg.size()), 1));
}


TEST_F(MasterGatewayTest, full_udp_loop_through_gateway)
{
    // End-to-end: fake a UDP client sending an ETG.8200 frame targeting the master OD (address=0),
    // run it through Gateway::fetchRequest() + Bus::addGatewayMessage() + Gateway::processPendingRequests(),
    // and verify the reply comes back out of the same socket.
    auto socket = std::make_shared<MockDiagSocket>();
    using namespace std::placeholders;
    Gateway gateway{socket, std::bind(&Bus::addGatewayMessage, &bus, _1, _2, _3)};

    constexpr uint16_t GATEWAY_INDEX = 5;

    uint32_t data{0};
    uint32_t data_size = sizeof(data);
    mailbox::request::SDOMessage sdo_msg{MBX_SIZE, MBX_SIZE, 0x1018, 2, false, CoE::SDO::request::UPLOAD, &data, &data_size, 1ms};

    std::vector<uint8_t> udp_frame(sizeof(EthercatHeader) + sdo_msg.size());
    auto* eth_header = reinterpret_cast<EthercatHeader*>(udp_frame.data());
    eth_header->type = EthercatType::MAILBOX;
    eth_header->len  = sdo_msg.size() & 0x7ff;
    std::memcpy(udp_frame.data() + sizeof(EthercatHeader), sdo_msg.data(), sdo_msg.size());

    EXPECT_CALL(*socket, recv(_, _))
        .WillOnce([&](void* frame, int32_t frame_size) -> std::tuple<int32_t, uint16_t>
        {
            EXPECT_GE(frame_size, static_cast<int32_t>(udp_frame.size()));
            std::memcpy(frame, udp_frame.data(), udp_frame.size());
            return {static_cast<int32_t>(udp_frame.size()), GATEWAY_INDEX};
        });

    EXPECT_CALL(*socket, sendTo(_, _, GATEWAY_INDEX))
        .WillOnce([&](void const* frame, int32_t size, uint16_t) -> int32_t
        {
            auto const* hdr = reinterpret_cast<EthercatHeader const*>(frame);
            EXPECT_EQ(EthercatType::MAILBOX, hdr->type);

            auto const* mbx_hdr = reinterpret_cast<mailbox::Header const*>(
                static_cast<uint8_t const*>(frame) + sizeof(EthercatHeader));
            auto const* coe     = pointData<CoE::Header>(mbx_hdr);
            auto const* sdo     = pointData<CoE::ServiceData>(coe);
            auto const* payload = pointData<uint32_t>(sdo);

            EXPECT_EQ(0u,                            mbx_hdr->address);
            EXPECT_EQ(CoE::Service::SDO_RESPONSE,    coe->service);
            EXPECT_EQ(CoE::SDO::response::UPLOAD,    sdo->command);
            EXPECT_EQ(testIdentity().product_code,   *payload);
            return size;
        });

    gateway.fetchRequest();
    gateway.processPendingRequests();
}


static std::vector<uint8_t> createInformationRequest(uint8_t opcode, std::vector<uint8_t> const& arguments)
{
    std::size_t const size = sizeof(mailbox::Header) + sizeof(CoE::Header) + sizeof(CoE::ServiceDataInfo) + arguments.size();
    auto raw = createRawRequest(size, static_cast<uint16_t>(size - sizeof(mailbox::Header)), CoE::Service::SDO_INFORMATION);
    auto* sdo = pointData<CoE::ServiceDataInfo>(pointData<CoE::Header>(pointData<mailbox::Header>(raw.data())));
    sdo->opcode = opcode;
    std::memcpy(pointData<uint8_t>(sdo), arguments.data(), arguments.size());
    return raw;
}


// A tool sends its request without padding: the size of the datagram says nothing about the reply it accepts.
TEST_F(MasterGatewayTest, sdo_information_request_without_padding_is_served)
{
    struct Case
    {
        char const* name;
        uint8_t     opcode;
        uint8_t     response;
        std::vector<uint8_t> arguments;
    };

    Case const cases[] = {
        {"GET_OD_LIST", CoE::SDO::information::GET_OD_LIST_REQ, CoE::SDO::information::GET_OD_LIST_RESP, {0x01, 0x00}},
        {"GET_OD",      CoE::SDO::information::GET_OD_REQ,      CoE::SDO::information::GET_OD_RESP,      {0x18, 0x10}},
        {"GET_ED",      CoE::SDO::information::GET_ED_REQ,      CoE::SDO::information::GET_ED_RESP,      {0x18, 0x10, 0x01, 0x00}},
    };

    for (auto const& test : cases)
    {
        auto raw = createInformationRequest(test.opcode, test.arguments);
        auto gw_msg = bus.addGatewayMessage(raw.data(), static_cast<int32_t>(raw.size()), 9);
        ASSERT_NE(nullptr, gw_msg) << test.name;

        auto const* reply = reinterpret_cast<mailbox::Header const*>(gw_msg->data());
        EXPECT_EQ(mailbox::Type::CoE, reply->type) << test.name;
        EXPECT_EQ(test.response, pointData<CoE::ServiceDataInfo>(pointData<CoE::Header>(reply))->opcode) << test.name;
        EXPECT_EQ(sizeof(mailbox::Header) + reply->len, gw_msg->size()) << test.name;
    }
}


TEST_F(MasterGatewayTest, every_abort_carries_its_code)
{
    dict_.push_back(CoE::Object{0x2000, CoE::ObjectCode::VAR, "Value", {}});
    CoE::addEntry<uint32_t>(dict_.back(), 0, 32, 0, CoE::Access::WRITE, CoE::DataType::UNSIGNED32, "Value", 0);
    dict_.push_back(CoE::Object{0x2001, CoE::ObjectCode::VAR, "Text", {}});
    CoE::addEntry<char const*>(dict_.back(), 0, 2 * MBX_SIZE * 8, 0, CoE::Access::READ, CoE::DataType::VISIBLE_STRING, "Text", std::string(2 * MBX_SIZE, 'k').c_str());

    auto createSDO = [](uint8_t command, uint16_t index, uint32_t size, uint16_t payload)
    {
        auto raw = createRawRequest(sizeof(mailbox::Header) + 10 + payload, static_cast<uint16_t>(10 + payload), CoE::Service::SDO_REQUEST);
        raw[8] = command;
        std::memcpy(raw.data() + 9, &index, sizeof(index));
        std::memcpy(raw.data() + 12, &size, sizeof(size));
        return raw;
    };
    auto exchange = [&](std::vector<uint8_t> const& raw)
    {
        auto gw_msg = bus.addGatewayMessage(raw.data(), static_cast<int32_t>(raw.size()), 14);
        return std::vector<uint8_t>(gw_msg->data(), gw_msg->data() + gw_msg->size());
    };
    auto check = [](std::vector<uint8_t> const& reply, uint32_t code)
    {
        ASSERT_EQ(16u, reply.size());
        EXPECT_EQ(0, std::memcmp(reply.data() + 12, &code, sizeof(code)));
    };

    check(exchange(createSDO(0x21, 0x2000, 40, 40)), CoE::SDO::abort::DATA_TYPE_LENGTH_MISMATCH);
    exchange(createSDO(0x40, 0x2001, 0, 0));
    check(exchange(createSDO(0x70, 0, 0, 0)), CoE::SDO::abort::TOGGLE_BIT_NOT_ALTERNATED);
    exchange(createSDO(0x21, 0x2000, 4, 0));
    check(exchange(createSDO(0x10, 0, 0, 0)), CoE::SDO::abort::TOGGLE_BIT_NOT_ALTERNATED);
    check(exchange(createInformationRequest(CoE::SDO::information::GET_OD_REQ, {0x99, 0x99})), CoE::SDO::abort::OBJECT_DOES_NOT_EXIST);
}


static CoE::Dictionary createCrowdedDictionary()
{
    MasterOD od(testIdentity());
    CoE::Dictionary dict = od.createDictionary();
    od.populate(dict, std::vector<Slave>(300)); // its object list takes 3 messages of MBX_SIZE
    return dict;
}


TEST_F(MasterGatewayTest, a_fragmented_reply_does_not_answer_the_next_request)
{
    dict_ = createCrowdedDictionary();
    auto const list = createInformationRequest(CoE::SDO::information::GET_OD_LIST_REQ, {0x01, 0x00});
    ASSERT_NE(nullptr, bus.addGatewayMessage(list.data(), static_cast<int32_t>(list.size()), 1));

    auto const description = createInformationRequest(CoE::SDO::information::GET_OD_REQ, {0x18, 0x10});
    auto gw_msg = bus.addGatewayMessage(description.data(), static_cast<int32_t>(description.size()), 2);
    ASSERT_NE(nullptr, gw_msg);
    auto const* coe = pointData<CoE::Header>(reinterpret_cast<mailbox::Header const*>(gw_msg->data()));
    EXPECT_EQ(CoE::SDO::information::GET_OD_RESP, pointData<CoE::ServiceDataInfo>(coe)->opcode);
}


static void checkObjectList(CoE::Dictionary const& dict, mailbox::request::GatewayMessage const& message, uint16_t address)
{
    std::vector<uint16_t> objects;
    uint8_t const* const end = message.data() + message.size();
    for (uint8_t const* reply = message.data(); reply < end;)
    {
        auto const* header = reinterpret_cast<mailbox::Header const*>(reply);
        EXPECT_EQ(address, header->address);
        reply += sizeof(mailbox::Header) + header->len;
        auto const* index = pointData<uint16_t>(pointData<CoE::ServiceDataInfo>(pointData<CoE::Header>(header)));
        if (objects.empty())
        {
            index += 1; // the list type comes before the first object
        }
        objects.insert(objects.end(), index, reinterpret_cast<uint16_t const*>(reply));
    }

    std::vector<uint16_t> expected;
    for (auto const& object : dict)
    {
        expected.push_back(object.index);
    }
    EXPECT_EQ(expected, objects);
}


TEST_F(MasterGatewayTest, a_fragmented_list_of_the_master_is_complete)
{
    dict_ = createCrowdedDictionary();
    auto const list = createInformationRequest(CoE::SDO::information::GET_OD_LIST_REQ, {0x01, 0x00});
    auto gw_msg = bus.addGatewayMessage(list.data(), static_cast<int32_t>(list.size()), 1);
    ASSERT_NE(nullptr, gw_msg);
    checkObjectList(dict_, *gw_msg, 0);
}


TEST_F(MasterGatewayTest, a_fragmented_list_of_a_slave_is_complete)
{
    dict_ = createCrowdedDictionary();
    mailbox::response::Mailbox& slave = mbx;
    mailbox::request::Mailbox master;
    master.recv_size = MBX_SIZE;
    master.send_size = MBX_SIZE;

    auto list = createInformationRequest(CoE::SDO::information::GET_OD_LIST_REQ, {0x01, 0x00});
    reinterpret_cast<mailbox::Header*>(list.data())->address = 1003;
    auto gw_msg = master.createGatewayMessage(list.data(), static_cast<int32_t>(list.size()), 1, 1s);
    auto request = master.send();
    slave.handleMessage({request->data(), request->data() + request->size()});
    slave.process();
    for (auto reply = slave.popReply(); not reply.empty(); reply = slave.popReply())
    {
        EXPECT_EQ(mailbox::request::MessageStatus::RUNNING, gw_msg->status());
        EXPECT_TRUE(master.receive(reply.data()));
    }
    EXPECT_EQ(mailbox::request::MessageStatus::SUCCESS, gw_msg->status());
    checkObjectList(dict_, *gw_msg, 1003);
}


TEST_F(MasterGatewayTest, a_reply_fits_in_a_gateway_frame)
{
    dict_ = createCrowdedDictionary();
    dict_[1].entries.clear();
    CoE::addEntry<char const*>(dict_[1], 0, 2000 * 8, 0, CoE::Access::READ, CoE::DataType::VISIBLE_STRING, "Text", std::string(2000, 'k').c_str());
    mailbox::response::Mailbox big{4096};
    big.enableCoE(dict_);
    bus.setMasterMailbox(&big);

    uint32_t data{0};
    uint32_t data_size = sizeof(data);
    mailbox::request::SDOMessage sdo_msg{MBX_SIZE, MBX_SIZE, dict_[1].index, 0, false, CoE::SDO::request::UPLOAD, &data, &data_size, 1ms};
    auto gw_msg = bus.addGatewayMessage(sdo_msg.data(), static_cast<int32_t>(sdo_msg.size()), 15);
    ASSERT_NE(nullptr, gw_msg);
    EXPECT_EQ(16u, gw_msg->size());     // the size alone: the value comes in segments
    EXPECT_EQ(4096u, big.replySize());  // the limit is the one of the gateway, not of the mailbox
}


TEST_F(MasterGatewayTest, an_abort_does_not_wedge_the_master_object_dictionary)
{
    // A message the dispatcher does not serve used to stay queued forever, and max_msgs is 1: every
    // later request was then answered NO_MORE_MEMORY for the process lifetime.
    uint32_t data{0};
    uint32_t data_size = sizeof(data);
    mailbox::request::SDOMessage sdo_msg{MBX_SIZE, MBX_SIZE, 0x1018, 1, false, CoE::SDO::request::UPLOAD, &data, &data_size, 1ms};

    std::vector<uint8_t> abort_request(sdo_msg.data(), sdo_msg.data() + sdo_msg.size());
    pointData<CoE::ServiceData>(pointData<CoE::Header>(
        pointData<mailbox::Header>(abort_request.data())))->command = CoE::SDO::request::ABORT;

    auto aborted = bus.addGatewayMessage(abort_request.data(), static_cast<int32_t>(abort_request.size()), 11);
    ASSERT_NE(nullptr, aborted);
    EXPECT_EQ(mailbox::Error::INVALID_HEADER, mailboxErrorDetail(aborted->data()));

    // The dictionary must still answer afterwards.
    auto served = bus.addGatewayMessage(sdo_msg.data(), static_cast<int32_t>(sdo_msg.size()), 12);
    ASSERT_NE(nullptr, served);
    auto const* reply = reinterpret_cast<mailbox::Header const*>(served->data());
    auto const* sdo   = pointData<CoE::ServiceData>(pointData<CoE::Header>(reply));
    EXPECT_EQ(CoE::SDO::response::UPLOAD, sdo->command);
    EXPECT_EQ(testIdentity().vendor_id, *pointData<uint32_t>(sdo));
}
