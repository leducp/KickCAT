#include <gtest/gtest.h>
#include <limits>
#include <system_error>

#include "kickcat/utils/xsd.h"

using namespace kickcat;

TEST(XSD, trim)
{
    EXPECT_EQ(xsd::trim(" \t\r\nUINT \n"), "UINT");
    EXPECT_EQ(xsd::trim("a b"),             "a b");
    EXPECT_EQ(xsd::trim(" \n "),            "");
    EXPECT_EQ(xsd::trim("\vx\f"),           "\vx\f");
}

TEST(XSD, hexdec)
{
    EXPECT_EQ(xsd::parseHexDec("42").value(),      42);
    EXPECT_EQ(xsd::parseHexDec("+42").value(),     42);
    EXPECT_EQ(xsd::parseHexDec("-1").value(),      -1);
    EXPECT_EQ(xsd::parseHexDec(" #x1A ").value(),  0x1A);
    EXPECT_EQ(xsd::parseHexDec("0x1a").value(),    0x1A);
    EXPECT_EQ(xsd::parseHexDec("#xFFFFFFFFFFFFFFFF").value(),   -1);   // ULINT keeps its bit pattern
    EXPECT_EQ(xsd::parseHexDec("18446744073709551615").value(), -1);

    for (char const* bad : {"", "-", "#x", "12abc", "1 2", "#x-1", "#x0x12", "#x 12", "0x0x12"})
    {
        EXPECT_EQ(xsd::parseHexDec(bad).error(), std::errc::invalid_argument) << bad;
    }
    EXPECT_EQ(xsd::parseHexDec("#x10000000000000000").error(),  std::errc::result_out_of_range);
    EXPECT_EQ(xsd::parseHexDec("18446744073709551616").error(), std::errc::result_out_of_range);
    EXPECT_EQ(xsd::parseHexDec("-9223372036854775809").error(), std::errc::result_out_of_range);
    EXPECT_EQ(xsd::parseHexDec("-9223372036854775808").value(), std::numeric_limits<int64_t>::min());
}

TEST(XSD, boolean)
{
    EXPECT_TRUE (xsd::parseBoolean("1").value());
    EXPECT_TRUE (xsd::parseBoolean(" true ").value());
    EXPECT_FALSE(xsd::parseBoolean("0").value());
    EXPECT_FALSE(xsd::parseBoolean("false").value());
    EXPECT_EQ(xsd::parseBoolean("yes").error(),  std::errc::invalid_argument);
    EXPECT_EQ(xsd::parseBoolean("TRUE").error(), std::errc::invalid_argument);
}

TEST(XSD, hexbinary)
{
    EXPECT_EQ(xsd::parseHexBinary("0102ff").value(), (std::vector<uint8_t>{0x01, 0x02, 0xff}));
    EXPECT_EQ(xsd::parseHexBinary(" 01 02\n FF ").value(), (std::vector<uint8_t>{0x01, 0x02, 0xff}));
    EXPECT_TRUE(xsd::parseHexBinary("").value().empty());
    EXPECT_EQ(xsd::parseHexBinary("012").error(), std::errc::invalid_argument);
    EXPECT_EQ(xsd::parseHexBinary("zz").error(),  std::errc::invalid_argument);
}
