// FoE end to end: a real master Bus transfers files with an emulated slave built from an ESI
// and served by a DirectoryStorage, over the in-process loopback.
#include <gtest/gtest.h>

#include <memory>
#include <numeric>
#include <string>
#include <tuple>
#include <vector>

#include "mocks/Time.h"

#include "kickcat/Bus.h"
#include "kickcat/CoE/mailbox/request.h"
#include "kickcat/FoE/protocol.h"
#include "kickcat/Link.h"
#include "kickcat/LoopbackSocket.h"
#include "kickcat/OS/Filesystem.h"
#include "kickcat/SocketNull.h"
#include "kickcat/simulation/SimulatedSlave.h"

using namespace kickcat;

namespace
{
    constexpr char const* CONFIG = "foe_sim_test.json";
    constexpr char const* DIR    = "foe_sim_test_dir";
    constexpr char const* ESI    = "ecat402-drive.xml";
    constexpr char const* ASYMMETRIC_ESI = "foe_sim_test_asymmetric.xml";
    constexpr char const* BOOT_ESI = "foe_sim_test_boot.xml";

    class FoESimTest : public testing::Test
    {
    protected:
        void SetUp() override
        {
            resetMockClock();
            ASSERT_TRUE(filesystem::createDirectory(DIR));
        }

        void TearDown() override
        {
            resetMockClock();
            bus_.reset();
            link_.reset();
            loopback_.reset();
            sim_.reset();
            EXPECT_TRUE(filesystem::removeFile(CONFIG));
            EXPECT_TRUE(filesystem::removeFile(ASYMMETRIC_ESI));
            EXPECT_TRUE(filesystem::removeFile(BOOT_ESI));
            std::vector<filesystem::Entry> entries = filesystem::list(DIR).value();
            for (auto const& entry : entries)
            {
                EXPECT_TRUE(filesystem::removeFile(filesystem::join(DIR, entry.name)));
            }
            EXPECT_TRUE(filesystem::removeDirectory(DIR));
        }

        // The ESI fixture sits beside the binary, as does the config.
        void start(std::string const& extra_params = "", std::string const& esi = ESI)
        {
            ASSERT_TRUE(filesystem::writeFile(CONFIG, "{\"esi\": \"" + esi + "\", \"foe_dir\": \"" + DIR + "\"" + extra_params + "}"));

            sim_ = std::make_unique<sim::SimulatedSlave>(sim::buildSlave(CONFIG));
            sim_->slave->start();

            loopback_ = std::make_shared<LoopbackSocket>(std::vector<EmulatedESC*>{sim_->esc.get()},
                                                         [this]() { sim_->slave->routine(); });
            link_ = std::make_shared<Link>(loopback_, std::make_shared<SocketNull>(), [](){});
            bus_  = std::make_unique<Bus>(link_);
            bus_->init(100ms);
            ASSERT_EQ(1u, bus_->slaves().size());
        }

        Slave& slave()
        {
            return bus_->slaves().at(0);
        }

        std::unique_ptr<sim::SimulatedSlave> sim_;
        std::shared_ptr<LoopbackSocket> loopback_;
        std::shared_ptr<Link> link_;
        std::unique_ptr<Bus> bus_;
    };
}

TEST_F(FoESimTest, write_then_read)
{
    start();

    // Several packets, with a partial last one: kept small since every now() burns 1ms of mock time
    std::vector<uint8_t> file(700);
    std::iota(file.begin(), file.end(), uint8_t{3});

    bus_->writeFoE(slave(), "fw.bin", 0, file);
    ASSERT_EQ(file, filesystem::readFile(filesystem::join(DIR, "fw.bin")).value());

    std::vector<uint8_t> read_back;
    bus_->readFoE(slave(), "fw.bin", 0, read_back);
    ASSERT_EQ(file, read_back);

    // CoE is still served next to FoE
    uint32_t vendor_id = 0;
    uint32_t size = sizeof(vendor_id);
    bus_->readSDO(slave(), 0x1018, 1, Bus::Access::PARTIAL, &vendor_id, &size);
    ASSERT_EQ(slave().sii.info.vendor_id, vendor_id);
}

TEST_F(FoESimTest, not_found)
{
    start();

    std::vector<uint8_t> file;
    try
    {
        bus_->readFoE(slave(), "missing.bin", 0, file);
        FAIL() << "readFoE shall throw";
    }
    catch (ErrorFoE const& e)
    {
        ASSERT_EQ(FoE::result::NOT_FOUND, e.code());
    }
}

TEST_F(FoESimTest, password)
{
    start(", \"foe_password\": 4660");

    try
    {
        bus_->writeFoE(slave(), "fw.bin", 0x1111, {1, 2, 3});
        FAIL() << "writeFoE shall throw";
    }
    catch (ErrorFoE const& e)
    {
        ASSERT_EQ(FoE::result::NO_RIGHTS, e.code());
    }

    bus_->writeFoE(slave(), "fw.bin", 0x1234, {1, 2, 3});
    ASSERT_EQ((std::vector<uint8_t>{1, 2, 3}), filesystem::readFile(filesystem::join(DIR, "fw.bin")).value());
}

TEST_F(FoESimTest, firmware_update_in_bootstrap)
{
    // The fixture bootstrap mailbox matches the standard one: move it and make it asymmetric
    // (0x1800 256 bytes from the master, 0x1900 128 bytes to the master)
    std::vector<uint8_t> raw = filesystem::readFile(ESI).value();
    std::string esi{raw.begin(), raw.end()};
    std::string const standard = "<BootStrap>0010800000148000</BootStrap>";
    std::size_t pos = esi.find(standard);
    ASSERT_NE(std::string::npos, pos);
    esi.replace(pos, standard.size(), "<BootStrap>0018000100198000</BootStrap>");
    ASSERT_TRUE(filesystem::writeFile(BOOT_ESI, esi));

    start("", BOOT_ESI);
    uint16_t standard_recv_offset = slave().mailbox.recv_offset;

    bus_->enterBootstrap(slave());
    ASSERT_EQ(State::BOOT, sim_->slave->state());
    ASSERT_EQ(slave().sii.info.bootstrap_recv_mbx_offset, slave().mailbox.recv_offset);
    ASSERT_EQ(256, slave().mailbox.recv_size);
    ASSERT_EQ(128, slave().mailbox.send_size);
    ASSERT_NE(standard_recv_offset, slave().mailbox.recv_offset);

    std::vector<uint8_t> firmware(500);
    std::iota(firmware.begin(), firmware.end(), uint8_t{11});
    bus_->writeFoE(slave(), "firmware.bin", 0, firmware);
    ASSERT_EQ(firmware, filesystem::readFile(filesystem::join(DIR, "firmware.bin")).value());

    // Only FoE is served in the Bootstrap state
    uint32_t vendor_id = 0;
    uint32_t size = sizeof(vendor_id);
    ASSERT_THROW(bus_->readSDO(slave(), 0x1018, 1, Bus::Access::PARTIAL, &vendor_id, &size, 10ms), std::exception);

    bus_->exitBootstrap(slave());
    ASSERT_EQ(State::PRE_OP, sim_->slave->state());
    ASSERT_EQ(standard_recv_offset, slave().mailbox.recv_offset);

    size = sizeof(vendor_id);
    bus_->readSDO(slave(), 0x1018, 1, Bus::Access::PARTIAL, &vendor_id, &size);
    ASSERT_EQ(slave().sii.info.vendor_id, vendor_id);
}

TEST_F(FoESimTest, sdo_upload_client_buffer_too_small_then_next_request)
{
    // A 24-byte send mailbox makes the upload of a 10-byte object a segmented one
    std::vector<uint8_t> raw = filesystem::readFile(ESI).value();
    std::string esi{raw.begin(), raw.end()};
    std::string const from = "DefaultSize=\"128\" StartAddress=\"#x1400\"";
    std::size_t pos = esi.find(from);
    ASSERT_NE(std::string::npos, pos);
    esi.replace(pos, from.size(), "DefaultSize=\"24\" StartAddress=\"#x1400\"");
    ASSERT_TRUE(filesystem::writeFile(ASYMMETRIC_ESI, esi));

    start("", ASYMMETRIC_ESI);
    ASSERT_EQ(24, slave().mailbox.send_size);

    // The client gives up each transfer, more often than the slave has room for pending messages
    for (int i = 0; i < 3; ++i)
    {
        uint8_t too_small[6] = {0};
        uint32_t size = sizeof(too_small);
        auto sdo = slave().mailbox.createSDO(0x5ee4, 0, false, CoE::SDO::request::UPLOAD, too_small, &size, 1s);
        bus_->waitForMessage(sdo);
        ASSERT_EQ(mailbox::request::MessageStatus::COE_CLIENT_BUFFER_TOO_SMALL, sdo->status());
    }

    // The slave is not left in the middle of a transfer: it serves the next requests
    uint8_t version[10] = {0};
    uint32_t size = sizeof(version);
    bus_->readSDO(slave(), 0x5ee4, 0, Bus::Access::PARTIAL, version, &size);
    ASSERT_EQ(10u, size);

    uint32_t vendor_id = 0;
    size = sizeof(vendor_id);
    bus_->readSDO(slave(), 0x1018, 1, Bus::Access::PARTIAL, &vendor_id, &size);
    ASSERT_EQ(slave().sii.info.vendor_id, vendor_id);
}

TEST_F(FoESimTest, missing_directory)
{
    ASSERT_TRUE(filesystem::writeFile(CONFIG, "{\"esi\": \"ecat402-drive.xml\", \"foe_dir\": \"no_such_dir\"}"));
    ASSERT_THROW(sim::buildSlave(CONFIG), std::runtime_error);
}


class FoESimAsymmetricTest : public FoESimTest, public testing::WithParamInterface<std::tuple<int, int>>
{
};

TEST_P(FoESimAsymmetricTest, mailbox_sizes)
{
    auto [receive, send] = GetParam();

    // Fixture: 128-byte receive/send mailboxes at 0x1000/0x1400.
    std::vector<uint8_t> raw = filesystem::readFile(ESI).value();
    std::string esi{raw.begin(), raw.end()};
    auto resize = [&](std::string const& address, int size)
    {
        std::string const from = "DefaultSize=\"128\" StartAddress=\"" + address + "\"";
        std::size_t pos = esi.find(from);
        ASSERT_NE(std::string::npos, pos);
        esi.replace(pos, from.size(), "DefaultSize=\"" + std::to_string(size) + "\" StartAddress=\"" + address + "\"");
    };
    resize("#x1000", receive);
    resize("#x1400", send);
    ASSERT_TRUE(filesystem::writeFile(ASYMMETRIC_ESI, esi));

    start("", ASYMMETRIC_ESI);
    ASSERT_EQ(receive, slave().mailbox.recv_size);
    ASSERT_EQ(send, slave().mailbox.send_size);

    std::vector<uint8_t> file(700);
    std::iota(file.begin(), file.end(), uint8_t{5});
    bus_->writeFoE(slave(), "fw.bin", 0, file);
    std::vector<uint8_t> read_back;
    bus_->readFoE(slave(), "fw.bin", 0, read_back);
    ASSERT_EQ(file, read_back);

    uint32_t vendor_id = 0;
    uint32_t size = sizeof(vendor_id);
    bus_->readSDO(slave(), 0x1018, 1, Bus::Access::PARTIAL, &vendor_id, &size);
    ASSERT_EQ(slave().sii.info.vendor_id, vendor_id);

    std::vector<uint8_t> list(4096);
    uint32_t list_size = static_cast<uint32_t>(list.size());
    auto info = slave().mailbox.createSDOInfoGetODList(CoE::SDO::information::ListType::ALL, list.data(), &list_size, 1s);
    bus_->waitForMessage(info);
    ASSERT_EQ(mailbox::request::MessageStatus::SUCCESS, info->status());
    ASSERT_GT(list_size, static_cast<uint32_t>(send));
    ASSERT_EQ(sizeof(uint16_t) * (1 + sim_->dictionary->size()), list_size);
}

INSTANTIATE_TEST_SUITE_P(Sizes, FoESimAsymmetricTest, testing::Values(std::make_tuple(200, 96), std::make_tuple(96, 200)));
