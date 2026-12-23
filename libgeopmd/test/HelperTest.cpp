/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "gtest/gtest.h"

#include <climits>
#include <cmath>
#include <cstdint>
#include <fcntl.h>
#include <fstream>
#include <string>
#include <vector>
#include <unistd.h>

#include "geopm/Helper.hpp"
#include "geopm_field.h"
#include "geopm_test.hpp"

TEST(HelperTest, string_split)
{
    std::vector<std::string> result;
    std::vector<std::string> expected;

    result = geopm::string_split("", " ");
    expected = {};
    EXPECT_EQ(expected, result);

    result = geopm::string_split(":", ":");
    expected = {"", ""};
    EXPECT_EQ(expected, result);

    result = geopm::string_split(" ", ":");
    expected = {" "};
    EXPECT_EQ(expected, result);

    result = geopm::string_split("one:two", " ");
    expected = {"one:two"};
    EXPECT_EQ(expected, result);

    result = geopm::string_split("one:two", ":");
    expected = {"one", "two"};
    EXPECT_EQ(expected, result);

    result = geopm::string_split(":one::two:three:", ":");
    expected = {"", "one", "", "two", "three", ""};
    EXPECT_EQ(expected, result);

    GEOPM_EXPECT_THROW_MESSAGE(geopm::string_split("one:two", ""),
                               GEOPM_ERROR_INVALID,
                               "invalid delimiter");
}

TEST(HelperTest, string_join)
{
    std::string result;
    result = geopm::string_join({}, ",");
    EXPECT_EQ("", result);

    result = geopm::string_join({"one"}, ":");
    EXPECT_EQ("one", result);

    result = geopm::string_join({"one", "two", "three"}, ", ");
    EXPECT_EQ("one, two, three", result);
}

TEST(HelperTest, string_begins_with)
{
    EXPECT_TRUE(geopm::string_begins_with("apple pie", "apple"));
    EXPECT_FALSE(geopm::string_begins_with("apple pie", "pie"));
    EXPECT_TRUE(geopm::string_begins_with("banana", "banana"));
    EXPECT_FALSE(geopm::string_begins_with("", "nothing"));
    EXPECT_TRUE(geopm::string_begins_with("nothing", ""));
}

TEST(HelperTest, string_ends_with)
{
    EXPECT_TRUE(geopm::string_ends_with("strawberry milkshake", "shake"));
    EXPECT_FALSE(geopm::string_ends_with("strawberry milkshake", "straw"));
    EXPECT_TRUE(geopm::string_ends_with("orange", "orange"));
    EXPECT_FALSE(geopm::string_ends_with("", "plum"));
    EXPECT_TRUE(geopm::string_ends_with("plum", ""));
}

TEST(HelperTest, pid_to)
{
    unsigned int uid = getuid();
    unsigned int gid = getgid();
    unsigned int pid = getpid();
    EXPECT_EQ(uid, geopm::pid_to_uid(pid));
    EXPECT_EQ(gid, geopm::pid_to_gid(pid));
}


TEST(HelperTest, has_cap_sys_admin)
{
    GEOPM_TEST_EXTENDED("Capabilities requirements");
    if (getuid() != 0) {
        EXPECT_FALSE(geopm::has_cap_sys_admin());
        EXPECT_FALSE(geopm::has_cap_sys_admin(getpid()));
    }
    else {
        std::cerr << "Warning: running unit tests as \"root\" user is not advised\n";
        EXPECT_TRUE(geopm::has_cap_sys_admin());
        EXPECT_TRUE(geopm::has_cap_sys_admin(getpid()));
    }
}

TEST(HelperTest, has_cap_sys_admin_effective)
{
    // Compare with the effective capability set reported by the kernel
    std::ifstream status_file("/proc/self/status");
    std::string line;
    uint64_t cap_eff = 0;
    bool is_found = false;
    while (std::getline(status_file, line)) {
        if (geopm::string_begins_with(line, "CapEff:")) {
            cap_eff = std::stoull(line.substr(7), nullptr, 16);
            is_found = true;
        }
    }
    ASSERT_TRUE(is_found);
    const uint64_t cap_sys_admin_bit = 1ULL << 21;
    const bool expected = (cap_eff & cap_sys_admin_bit) != 0;
    EXPECT_EQ(expected, geopm::has_cap_sys_admin());
    EXPECT_EQ(expected, geopm::has_cap_sys_admin(getpid()));
    GEOPM_EXPECT_THROW_MESSAGE(geopm::has_cap_sys_admin(0),
                               GEOPM_ERROR_INVALID, "invalid pid");
    GEOPM_EXPECT_THROW_MESSAGE(geopm::has_cap_sys_admin(-1),
                               GEOPM_ERROR_INVALID, "invalid pid");
}

TEST(HelperTest, read_symlink_target)
{
    static const std::string SYMLINK_PATH = "/tmp/HelperTest_read_symlink_target_" +
                                            std::to_string(getpid());
    int err = symlink("/some/made/up/path", SYMLINK_PATH.c_str());
    ASSERT_EQ(0, err) << "Unable to create symlink at " << SYMLINK_PATH;
    EXPECT_NO_THROW({
        EXPECT_EQ("/some/made/up/path", geopm::read_symlink_target(SYMLINK_PATH));
    });
    err = unlink(SYMLINK_PATH.c_str());
    ASSERT_NE(-1, err) << "Unable to remove symlink at " << SYMLINK_PATH;

    err = open(SYMLINK_PATH.c_str(), O_RDWR|O_CREAT, 0644);
    ASSERT_NE(-1, err) << "Unable to create non-symlink file at " << SYMLINK_PATH
                       << " Reason: " << strerror(errno);
    EXPECT_THROW(geopm::read_symlink_target(SYMLINK_PATH), geopm::Exception)
        << "Expect an exception when reading a symlink target of a non-symlink";
    err = unlink(SYMLINK_PATH.c_str());
    ASSERT_NE(-1, err) << "Unable to remove non-symlink file at " << SYMLINK_PATH;

    EXPECT_THROW(geopm::read_symlink_target(SYMLINK_PATH), geopm::Exception)
        << "Expect an exception when reading an absent symlink";
}

TEST(HelperTest, is_all_nan)
{
    EXPECT_TRUE(geopm::is_all_nan({NAN}));
    EXPECT_TRUE(geopm::is_all_nan({NAN, NAN}));
    EXPECT_TRUE(geopm::is_all_nan({}));
    EXPECT_TRUE(geopm::is_all_nan({std::nan("1")}));
    EXPECT_TRUE(geopm::is_all_nan({std::nanf("2")}));

    EXPECT_FALSE(geopm::is_all_nan({1.0}));
    EXPECT_FALSE(geopm::is_all_nan({1.0, 2.0}));
    EXPECT_FALSE(geopm::is_all_nan({1.0, NAN, 2.0}));
    EXPECT_FALSE(geopm::is_all_nan({NAN, NAN, 2.0}));
    EXPECT_FALSE(geopm::is_all_nan({1.0, NAN, NAN}));
}

TEST(HelperTest, string_format)
{
    EXPECT_EQ("0", geopm::string_format_double(0.0));
    EXPECT_EQ("0.5", geopm::string_format_double(0.5));
    EXPECT_EQ("0.000244140625", geopm::string_format_double(0.000244140625));
    EXPECT_EQ("6.103515625e-05", geopm::string_format_double(6.103515625e-05));
    EXPECT_EQ("0.7071067811865476", geopm::string_format_double(std::sqrt(2.0) / 2.0));
    EXPECT_EQ("1677607266.5", geopm::string_format_double(1677607266.5));
    EXPECT_EQ("nan", geopm::string_format_double(NAN));
    EXPECT_EQ("inf", geopm::string_format_double(INFINITY));
    EXPECT_EQ("-inf", geopm::string_format_double(-INFINITY));

    EXPECT_EQ("0", geopm::string_format_float(0.0));
    EXPECT_EQ("0.5", geopm::string_format_float(0.5));
    EXPECT_EQ("1.23457", geopm::string_format_float(1.23456789));
    EXPECT_EQ("nan", geopm::string_format_float(NAN));

    EXPECT_EQ("0", geopm::string_format_integer(0.0));
    EXPECT_EQ("-42", geopm::string_format_integer(-42.0));
    EXPECT_EQ("1024", geopm::string_format_integer(1024.0));
    EXPECT_EQ("nan", geopm::string_format_integer(NAN));

    EXPECT_EQ("0x00000000", geopm::string_format_hex(0.0));
    EXPECT_EQ("0x00001a2b", geopm::string_format_hex(0x1a2b));
    EXPECT_EQ("0x20000000000000",
              geopm::string_format_hex(static_cast<double>(0x20000000000000ULL)));
    EXPECT_EQ("NAN", geopm::string_format_hex(NAN));

    EXPECT_EQ("0x0000000000000000", geopm::string_format_raw64(0.0));
    EXPECT_EQ("0xffffffffffffffff",
              geopm::string_format_raw64(geopm_field_to_signal(0xFFFFFFFFFFFFFFFFULL)));
    EXPECT_EQ("0x0123456789abcdef",
              geopm::string_format_raw64(geopm_field_to_signal(0x0123456789abcdefULL)));
}

TEST(HelperTest, hostname)
{
    char expected[HOST_NAME_MAX + 1] = {};
    ASSERT_EQ(0, gethostname(expected, sizeof(expected)));
    expected[sizeof(expected) - 1] = '\0';
    const std::string actual = geopm::hostname();
    EXPECT_FALSE(actual.empty());
    EXPECT_EQ(std::string(expected), actual);
}

TEST(HelperTest, write_file_error)
{
    // Writes to /dev/full fail with ENOSPC when the stream is flushed
    if (access("/dev/full", W_OK) != 0) {
        GTEST_SKIP() << "/dev/full is not writable";
    }
    GEOPM_EXPECT_THROW_MESSAGE(geopm::write_file("/dev/full", "contents"),
                               ENOSPC, "could not be written");
}
