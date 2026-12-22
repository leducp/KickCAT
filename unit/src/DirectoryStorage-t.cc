#include <gtest/gtest.h>

#include <numeric>

#ifndef _WIN32
#include <unistd.h>
#endif

#include "kickcat/FoE/protocol.h"
#include "kickcat/OS/Filesystem.h"
#include "kickcat/simulation/DirectoryStorage.h"

using namespace kickcat;
using kickcat::sim::DirectoryStorage;

class DirectoryStorageTest : public testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(filesystem::createDirectory(DIR));
        config_.directory = DIR;
    }

    void TearDown() override
    {
        std::vector<filesystem::Entry> entries = filesystem::list(DIR).value();
        for (auto const& entry : entries)
        {
            EXPECT_TRUE(filesystem::removeFile(filesystem::join(DIR, entry.name)));
        }
        EXPECT_TRUE(filesystem::removeDirectory(DIR));
    }

    std::vector<uint8_t> readAll(FoE::AbstractReader& reader, uint32_t chunk)
    {
        std::vector<uint8_t> content;
        std::vector<uint8_t> buffer(chunk);
        uint32_t size = chunk;
        while (size == chunk)
        {
            size = reader.read(buffer.data(), chunk).value();
            content.insert(content.end(), buffer.begin(), buffer.begin() + size);
        }
        return content;
    }

    kickcat::result<void> writeFile(DirectoryStorage& storage, std::string_view name, std::vector<uint8_t> const& content)
    {
        auto writer = storage.openWrite(name, 0);
        if (not writer)
        {
            return kickcat::unexpected(writer.error());
        }
        auto written = (*writer)->write(content.data(), static_cast<uint32_t>(content.size()));
        if (not written)
        {
            return written;
        }
        return (*writer)->commit();
    }

    static constexpr char const* DIR = "foe_storage_test_dir";
    DirectoryStorage::Config config_;
};

TEST_F(DirectoryStorageTest, write_then_read)
{
    std::vector<uint8_t> file(100);
    std::iota(file.begin(), file.end(), uint8_t{0});

    DirectoryStorage storage{config_};
    {
        auto writer = storage.openWrite("fw.bin", 0);
        ASSERT_TRUE(writer);
        ASSERT_TRUE((*writer)->write(file.data(), 60));
        ASSERT_TRUE((*writer)->write(file.data() + 60, 40));
        ASSERT_TRUE((*writer)->commit());
    }
    ASSERT_EQ(file, filesystem::readFile(filesystem::join(DIR, "fw.bin")).value());

    auto reader = storage.openRead("fw.bin", 0);
    ASSERT_TRUE(reader);
    ASSERT_EQ(file, readAll(**reader, 32));
}

TEST_F(DirectoryStorageTest, uncommitted_write_leaves_no_file)
{
    uint8_t data[4] = {1, 2, 3, 4};
    DirectoryStorage storage{config_};
    {
        auto writer = storage.openWrite("fw.bin", 0);
        ASSERT_TRUE(writer);
        ASSERT_TRUE((*writer)->write(data, sizeof(data)));
    }
    ASSERT_FALSE(filesystem::exists(filesystem::join(DIR, "fw.bin")));
}

TEST_F(DirectoryStorageTest, not_found)
{
    ASSERT_TRUE(filesystem::createDirectory(filesystem::join(DIR, "sub")));

    DirectoryStorage storage{config_};
    ASSERT_EQ(FoE::result::NOT_FOUND, storage.openRead("missing", 0).error());
    ASSERT_EQ(FoE::result::NOT_FOUND, storage.openRead("sub", 0).error());
    ASSERT_TRUE(filesystem::removeDirectory(filesystem::join(DIR, "sub")));
}

TEST_F(DirectoryStorageTest, names_outside_directory_are_rejected)
{
    DirectoryStorage storage{config_};
    for (std::string_view name : {"", ".", "..", "../fw.bin", "sub/fw.bin", "sub\\fw.bin", "C:fw.bin", "fw\n.bin"})
    {
        EXPECT_EQ(FoE::result::ACCESS_DENIED, storage.openWrite(name, 0).error()) << name;
        EXPECT_EQ(FoE::result::ACCESS_DENIED, storage.openRead(name, 0).error()) << name;
    }
}

TEST_F(DirectoryStorageTest, password)
{
    config_.password = 0x1234;
    DirectoryStorage storage{config_};
    ASSERT_EQ(FoE::result::NO_RIGHTS, storage.openWrite("fw.bin", 0).error());
    ASSERT_EQ(FoE::result::NO_RIGHTS, storage.openWrite("fw.bin", 0x4321).error());
    ASSERT_TRUE(storage.openWrite("fw.bin", 0x1234));
}

TEST_F(DirectoryStorageTest, read_only)
{
    config_.read_only = true;
    DirectoryStorage storage{config_};
    ASSERT_EQ(FoE::result::ACCESS_DENIED, storage.openWrite("fw.bin", 0).error());
}

TEST_F(DirectoryStorageTest, max_size)
{
    config_.max_size = 8;
    uint8_t data[6] = {};
    DirectoryStorage storage{config_};
    auto writer = storage.openWrite("fw.bin", 0);
    ASSERT_TRUE(writer);
    ASSERT_TRUE((*writer)->write(data, sizeof(data)));
    ASSERT_EQ(FoE::result::DISK_FULL, (*writer)->write(data, sizeof(data)).error());
}

TEST_F(DirectoryStorageTest, concurrent_transfers)
{
    DirectoryStorage storage{config_};
    ASSERT_TRUE(writeFile(storage, "a.bin", {1, 2, 3}));

    auto writer = storage.openWrite("b.bin", 0);
    ASSERT_TRUE(writer);
    auto reader = storage.openRead("a.bin", 0);
    ASSERT_TRUE(reader);

    uint8_t data[2] = {4, 5};
    ASSERT_TRUE((*writer)->write(data, sizeof(data)));
    ASSERT_EQ((std::vector<uint8_t>{1, 2, 3}), readAll(**reader, 8));
    ASSERT_TRUE((*writer)->commit());
    ASSERT_EQ((std::vector<uint8_t>{4, 5}), filesystem::readFile(filesystem::join(DIR, "b.bin")).value());
}

#ifndef _WIN32
TEST_F(DirectoryStorageTest, links_never_reach_outside_files)
{
    constexpr char const* OUTSIDE = "foe_storage_test_outside.bin";
    ASSERT_TRUE(filesystem::writeFile(OUTSIDE, std::string{"secret"}));
    ASSERT_EQ(0, ::symlink((std::string{"../"} + OUTSIDE).c_str(), filesystem::join(DIR, "symlink.bin").c_str()));
    ASSERT_EQ(0, ::link(OUTSIDE, filesystem::join(DIR, "hardlink.bin").c_str()));

    DirectoryStorage storage{config_};
    for (std::string_view name : {"symlink.bin", "hardlink.bin"})
    {
        EXPECT_EQ(FoE::result::ACCESS_DENIED, storage.openRead(name, 0).error()) << name;

        // A write replaces the link by a regular file of the directory
        EXPECT_TRUE(writeFile(storage, name, {1, 2, 3, 4})) << name;
        EXPECT_TRUE(storage.openRead(name, 0)) << name;
    }

    std::vector<uint8_t> kept = filesystem::readFile(OUTSIDE).value();
    EXPECT_EQ("secret", std::string(kept.begin(), kept.end()));
    ASSERT_TRUE(filesystem::removeFile(OUTSIDE));
}
#endif
