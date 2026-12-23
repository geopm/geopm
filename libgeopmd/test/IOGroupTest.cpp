/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */

/// A sanity check that all registered IOGroups are internally consistent
/// with respect to the list of signals and controls they provide.  This
/// test can be used to check a new IOGroup plugin by loading it with
/// GEOPM_PLUGIN_PATH.

#include <vector>
#include <set>
#include <string>
#include <memory>

#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gtest/gtest.h"
#include "gmock/gmock.h"

#include "geopm/PluginFactory.hpp"
#include "geopm/IOGroup.hpp"
#include "geopm/PlatformTopo.hpp"
#include "geopm/Helper.hpp"
#include "geopm_plugin.hpp"
#include "geopm_version.h"
#include "geopm_test.hpp"

using geopm::PluginFactory;
using geopm::IOGroup;
using geopm::PlatformTopo;
using testing::Return;

class IOGroupTest : public ::testing::Test
{
    protected:
        IOGroupTest();
        void SetUp(void);
        PluginFactory<IOGroup> &m_factory;
        std::vector<std::string> m_plugin_names;
        std::vector<std::unique_ptr<IOGroup> > m_plugins;
};

IOGroupTest::IOGroupTest()
    : m_factory(geopm::iogroup_factory())
{

}

void IOGroupTest::SetUp()
{
    // Default plugins
    m_plugin_names = m_factory.plugin_names();
    for (const auto &name : m_plugin_names) {
        try {
            m_plugins.emplace_back(m_factory.make_plugin(name));
        }
        catch(const std::exception &ex) {
            std::cerr << "Warning: failed to load " << name << " IOGroup. "
                      << "The error was: " << ex.what() << std::endl;
        }
    }
}

TEST_F(IOGroupTest, signal_names_are_valid)
{
    for (const auto &group : m_plugins) {
        auto signal_names = group->signal_names();
        for (auto name : signal_names) {
            EXPECT_TRUE(group->is_valid_signal(name)) << name;
            EXPECT_NE(GEOPM_DOMAIN_INVALID, group->signal_domain_type(name)) << name;
            EXPECT_LT(-1, group->signal_behavior(name));
        }
    }
}

TEST_F(IOGroupTest, control_names_are_valid)
{
    for (const auto &group : m_plugins) {
        auto control_names = group->control_names();
        for (auto name : control_names) {
            EXPECT_TRUE(group->is_valid_control(name)) << name;
            EXPECT_NE(GEOPM_DOMAIN_INVALID, group->control_domain_type(name)) << name;
        }
    }
}

TEST_F(IOGroupTest, signals_have_agg_functions)
{
    std::vector<double> data {5.5, 6.6, 7.8, 9.0};
    for (const auto &group : m_plugins) {
        auto signal_names = group->signal_names();
        for (auto name : signal_names) {
            std::function<double(std::vector<double>)> func;
            EXPECT_NO_THROW(func = group->agg_function(name)) << name;
            EXPECT_NO_THROW(func(data)) << name;
        }
    }
}

TEST_F(IOGroupTest, signals_have_format_functions)
{
    double signal = 1.0;
    for (const auto &group : m_plugins) {
        auto signal_names = group->signal_names();
        for (auto name : signal_names) {
            std::function<std::string(double)> func;
            EXPECT_NO_THROW(func = group->format_function(name)) << name;
            EXPECT_NO_THROW(func(signal)) << name;
        }
    }
}

TEST_F(IOGroupTest, signals_have_descriptions)
{
    for (const auto &group : m_plugins) {
        auto signal_names = group->signal_names();
        for (auto name : signal_names) {
            EXPECT_NO_THROW(static_cast<void>(group->signal_description(name))) << name;
        }
    }
}

TEST_F(IOGroupTest, controls_have_descriptions)
{
    for (const auto &group : m_plugins) {
        auto control_names = group->control_names();
        for (auto name : control_names) {
            EXPECT_NO_THROW(static_cast<void>(group->control_description(name))) << name;
        }
    }
}

TEST_F(IOGroupTest, string_to_behavior)
{
    EXPECT_EQ(IOGroup::M_SIGNAL_BEHAVIOR_CONSTANT,
              IOGroup::string_to_behavior("constant"));
    EXPECT_EQ(IOGroup::M_SIGNAL_BEHAVIOR_MONOTONE,
              IOGroup::string_to_behavior("monotone"));
    EXPECT_EQ(IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
              IOGroup::string_to_behavior("variable"));
    EXPECT_EQ(IOGroup::M_SIGNAL_BEHAVIOR_LABEL,
              IOGroup::string_to_behavior("label"));

    GEOPM_EXPECT_THROW_MESSAGE(IOGroup::string_to_behavior("invalid"),
                               GEOPM_ERROR_INVALID, "invalid behavior string");
}

TEST(PluginLoadTest, skips_invalid_entries)
{
    // Use a prefix that matches no real plugin
    const std::string prefix = "libgeopmtestplugin_";
    const std::string plugin_dir = "PluginLoadTest-" + std::to_string(getpid());
    ASSERT_EQ(0, mkdir(plugin_dir.c_str(), S_IRWXU));
    const std::vector<int> so_version = geopm::shared_object_version();
    const std::string link_path = plugin_dir + "/" + prefix + "link.so." +
                                  std::to_string(so_version[0]) + "." +
                                  std::to_string(so_version[1]) + ".0";
    ASSERT_EQ(0, symlink("/dev/null", link_path.c_str()));
    const char *orig_env = getenv("GEOPM_PLUGIN_PATH");
    const std::string orig_plugin_path = orig_env != nullptr ? orig_env : "";
    // A symbolic link, an empty path segment, and a missing directory
    const std::string plugin_path = plugin_dir + "::" + plugin_dir + "-missing";
    ASSERT_EQ(0, setenv("GEOPM_PLUGIN_PATH", plugin_path.c_str(), 1));

    EXPECT_NO_THROW(geopm::plugin_load(prefix));

    if (orig_env != nullptr) {
        (void)setenv("GEOPM_PLUGIN_PATH", orig_plugin_path.c_str(), 1);
    }
    else {
        (void)unsetenv("GEOPM_PLUGIN_PATH");
    }
    (void)unlink(link_path.c_str());
    (void)rmdir(plugin_dir.c_str());
}
