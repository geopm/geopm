/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <stdint.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <cstdlib>
#include <sstream>
#include <fstream>
#include <string>
#include <map>
#include <set>
#include <libgen.h>
#include <algorithm>
#include <iomanip>
#include "gtest/gtest.h"
#include "gmock/gmock.h"
#include "geopm/json11.hpp"

#include "geopm_access.h"
#include "geopm_sched.h"
#include "geopm_hash.h"
#include "geopm_field.h"
#include "geopm/Helper.hpp"
#include "geopm/PlatformTopo.hpp"
#include "MSRIOImp.hpp"
#include "MSR.hpp"
#include "geopm/Exception.hpp"
#include "geopm/PluginFactory.hpp"
#include "MSRIOGroup.hpp"
#include "MockPlatformTopo.hpp"
#include "MockMSRIO.hpp"
#include "MockSaveControl.hpp"
#include "MockCpuid.hpp"
#include "geopm_test.hpp"
#include "geopm/Cpuid.hpp"
#include "geopm_pio.h"

using geopm::MSRIOGroup;
using geopm::PlatformTopo;
using geopm::Exception;
using geopm::MSR;
using testing::AnyNumber;
using testing::Return;
using testing::SetArgReferee;
using testing::_;
using testing::WithArg;
using testing::AtLeast;
using json11::Json;

class MSRIOGroupTest : public :: testing :: Test
{
    protected:
        void SetUp();
        std::vector<std::string> m_test_dev_path;
        std::unique_ptr<MSRIOGroup> m_msrio_group;
        std::shared_ptr<MockPlatformTopo> m_topo;
        std::shared_ptr<MockMSRIO> m_msrio;
        std::shared_ptr<MockSaveControl> m_mock_save_ctl;
        std::shared_ptr<MockCpuid> m_mock_cpuid;
        int m_num_package = 2;
        int m_num_core = 4;
        int m_num_cpu = 16;
        void mock_enable_fixed_counters(void);
};

class ScopedPluginPath final
{
    public:
        ScopedPluginPath(const std::string& env_var_name)
            : m_env_var_name(env_var_name)
            , m_old_path(geopm::get_env(env_var_name))
        {
            char tmp_path[GEOPM_NAME_MAX] = "/tmp/MSRIOGroupTestPluginPath_XXXXXX";
            char *rc = mkdtemp(tmp_path);
            if (rc == nullptr) {
                throw geopm::Exception("MSRIOGroupTest:ScopedPluginPath: mkdtemp() failed",
                                       errno ? errno : GEOPM_ERROR_RUNTIME,
                                       __FILE__, __LINE__);
            }
            m_path = tmp_path;

            int err = mkdir(m_path.c_str(), S_IRWXU);
            if (err != 0 && errno != EEXIST) {
                throw Exception("ScopedPluginPath: mkdir " + m_path,
                                errno, __FILE__, __LINE__);
            }

            setenv(m_env_var_name.c_str(), m_path.c_str(), true);
        }

        ~ScopedPluginPath()
        {
            setenv(m_env_var_name.c_str(), m_old_path.c_str(), true);
            for (auto &name : m_files) {
                (void)unlink(name.c_str());
            }
            (void)rmdir(m_path.c_str());
        }

        void write_file(const std::string &file_name, const std::string &contents)
        {
            geopm::write_file(m_path + '/' + file_name, contents);
            m_files.push_back(m_path + '/' + file_name);
        }

    private:
        std::string m_env_var_name;
        std::string m_path;
        std::string m_old_path;
        std::vector<std::string> m_files;
};

void MSRIOGroupTest::SetUp()
{
    m_topo = make_topo(m_num_package, m_num_core, m_num_cpu);
    m_msrio = std::make_shared<MockMSRIO>();
    m_mock_save_ctl = std::make_shared<MockSaveControl>();
    m_mock_cpuid = std::make_shared<MockCpuid>();

    // suppress warnings about num_domain and domain_nested calls
    EXPECT_CALL(*m_topo, num_domain(_)).Times(AtLeast(0));
    EXPECT_CALL(*m_topo, domain_nested(_, _, _)).Times(AtLeast(0));
    // suppress mock calls from initializing counter enables
    EXPECT_CALL(*m_msrio, write_msr(_, _, _, _)).Times(AtLeast(0));
    // suppress mock calls from initializing rdt signals
    EXPECT_CALL(*m_msrio, read_msr(_, _)).Times(AtLeast(0));
    EXPECT_CALL(*m_msrio, system_write_mask(_)).WillRepeatedly(Return(~0ULL));
    EXPECT_CALL(*m_mock_cpuid, cpuid()).WillRepeatedly(Return(MSRIOGroup::M_CPUID_SPR));
    // suppress mock calls from initializing MSR fields from JSON config
    EXPECT_CALL(*m_msrio, add_read(_, _, _)).Times(AnyNumber());
    EXPECT_CALL(*m_msrio, add_write(_, _, _)).Times(AnyNumber());
    EXPECT_CALL(*m_msrio, create_batch_context())
        .WillRepeatedly(Return(0));
    EXPECT_CALL(*m_mock_cpuid, rdt_info())
        .WillRepeatedly(Return(geopm::Cpuid::rdt_info_s{}));
    EXPECT_CALL(*m_mock_cpuid, pmc_bit_width())
        .WillRepeatedly(Return(48));
    EXPECT_CALL(*m_mock_cpuid, is_hwp_supported())
        .WillRepeatedly(Return(false));
    m_msrio_group = geopm::make_unique<MSRIOGroup>(*m_topo, m_msrio,
                                                   m_mock_cpuid,
                                                   m_mock_save_ctl);
}

TEST_F(MSRIOGroupTest, supported_cpuid)
{
    // Check that MSRIOGroup can be safely constructed for supported platforms
    std::vector<uint64_t> cpuids = {
        MSRIOGroup::M_CPUID_SNB,
        MSRIOGroup::M_CPUID_IVT,
        MSRIOGroup::M_CPUID_HSX,
        MSRIOGroup::M_CPUID_BDX,
        MSRIOGroup::M_CPUID_KNL,
        MSRIOGroup::M_CPUID_SKX,
        MSRIOGroup::M_CPUID_ICX,
        MSRIOGroup::M_CPUID_SPR,
        MSRIOGroup::M_CPUID_EMR,
        MSRIOGroup::M_CPUID_GNRSP,
        MSRIOGroup::M_CPUID_GNRAP,
        MSRIOGroup::M_CPUID_SRF,
        MSRIOGroup::M_CPUID_CWF,
        MSRIOGroup::M_CPUID_DMR,
    };
    for (auto id : cpuids) {
        try {
            std::shared_ptr<MockCpuid> cpuid_ptr = std::make_shared<MockCpuid>();
            EXPECT_CALL(*cpuid_ptr, cpuid())
                .WillRepeatedly(Return(id));
            EXPECT_CALL(*cpuid_ptr, rdt_info())
                .WillRepeatedly(Return(geopm::Cpuid::rdt_info_s{}));
            EXPECT_CALL(*cpuid_ptr, pmc_bit_width())
                .WillRepeatedly(Return(48));
            EXPECT_CALL(*cpuid_ptr, is_hwp_supported())
                .WillRepeatedly(Return(false));
            MSRIOGroup(*m_topo, m_msrio, cpuid_ptr, nullptr);

        }
        catch (const std::exception &ex) {
            FAIL() << "Could not construct MSRIOGroup for cpuid 0x"
                   << std::hex << id << std::dec << ": " << ex.what();
        }
    }
}

TEST_F(MSRIOGroupTest, gnr_drops_uncore_msrs)
{
    // Granite Rapids (Xeon 6 P-core) and Sierra Forest (Xeon E-core) moved
    // uncore frequency control from the MSR interface (0x620/0x621) to TPMI
    // while retaining RAPL on the MSR interface, so they share the Granite
    // Rapids MSR set: the uncore MSRs must not be exposed.
    for (auto id : {MSRIOGroup::M_CPUID_GNRSP, MSRIOGroup::M_CPUID_GNRAP,
                    MSRIOGroup::M_CPUID_SRF}) {
        auto cpuid_ptr = std::make_shared<MockCpuid>();
        EXPECT_CALL(*cpuid_ptr, cpuid()).WillRepeatedly(Return(id));
        EXPECT_CALL(*cpuid_ptr, rdt_info())
            .WillRepeatedly(Return(geopm::Cpuid::rdt_info_s{}));
        EXPECT_CALL(*cpuid_ptr, pmc_bit_width()).WillRepeatedly(Return(48));
        EXPECT_CALL(*cpuid_ptr, is_hwp_supported()).WillRepeatedly(Return(false));
        MSRIOGroup gnr_group(*m_topo, m_msrio, cpuid_ptr, nullptr);
        EXPECT_FALSE(gnr_group.is_valid_signal("MSR::UNCORE_RATIO_LIMIT:MAX_RATIO"));
        EXPECT_FALSE(gnr_group.is_valid_control("MSR::UNCORE_RATIO_LIMIT:MAX_RATIO"));
        EXPECT_FALSE(gnr_group.is_valid_signal("MSR::UNCORE_PERF_STATUS:FREQ"));
        // Power-management MSRs retained from Sapphire Rapids remain available.
        EXPECT_TRUE(gnr_group.is_valid_signal("MSR::PKG_ENERGY_STATUS:ENERGY"));
        EXPECT_TRUE(gnr_group.is_valid_control("MSR::PKG_POWER_LIMIT:PL1_POWER_LIMIT"));
    }
}

TEST_F(MSRIOGroupTest, emr_retains_spr_msrs)
{
    // Emerald Rapids is a Sapphire Rapids-generation part that keeps both
    // uncore frequency and RAPL on the MSR interface, so it shares the
    // Sapphire Rapids MSR set and retains the uncore MSRs that Granite Rapids
    // drops.
    auto cpuid_ptr = std::make_shared<MockCpuid>();
    EXPECT_CALL(*cpuid_ptr, cpuid()).WillRepeatedly(Return(MSRIOGroup::M_CPUID_EMR));
    EXPECT_CALL(*cpuid_ptr, rdt_info())
        .WillRepeatedly(Return(geopm::Cpuid::rdt_info_s{}));
    EXPECT_CALL(*cpuid_ptr, pmc_bit_width()).WillRepeatedly(Return(48));
    EXPECT_CALL(*cpuid_ptr, is_hwp_supported()).WillRepeatedly(Return(false));
    MSRIOGroup emr_group(*m_topo, m_msrio, cpuid_ptr, nullptr);
    EXPECT_TRUE(emr_group.is_valid_signal("MSR::UNCORE_RATIO_LIMIT:MAX_RATIO"));
    EXPECT_TRUE(emr_group.is_valid_control("MSR::UNCORE_RATIO_LIMIT:MAX_RATIO"));
    EXPECT_TRUE(emr_group.is_valid_signal("MSR::PKG_ENERGY_STATUS:ENERGY"));
    EXPECT_TRUE(emr_group.is_valid_control("MSR::PKG_POWER_LIMIT:PL1_POWER_LIMIT"));
}

TEST_F(MSRIOGroupTest, cwf_drops_tpmi_msrs)
{
    // Clearwater Forest (Xeon 6 E-core, Darkmont) moved both uncore frequency
    // control (0x620/0x621) and RAPL power/energy (0x606/0x610/0x611/0x618/
    // 0x619/0x61B/0x61C/0x614 and platform RAPL 0x64D/0x65C/0x666) from the MSR
    // interface to TPMI, so those MSRs must not be exposed.
    auto cpuid_ptr = std::make_shared<MockCpuid>();
    EXPECT_CALL(*cpuid_ptr, cpuid()).WillRepeatedly(Return(MSRIOGroup::M_CPUID_CWF));
    EXPECT_CALL(*cpuid_ptr, rdt_info())
        .WillRepeatedly(Return(geopm::Cpuid::rdt_info_s{}));
    EXPECT_CALL(*cpuid_ptr, pmc_bit_width()).WillRepeatedly(Return(48));
    EXPECT_CALL(*cpuid_ptr, is_hwp_supported()).WillRepeatedly(Return(false));
    MSRIOGroup cwf_group(*m_topo, m_msrio, cpuid_ptr, nullptr);
    // Uncore frequency MSRs are TPMI on Clearwater Forest.
    EXPECT_FALSE(cwf_group.is_valid_signal("MSR::UNCORE_RATIO_LIMIT:MAX_RATIO"));
    EXPECT_FALSE(cwf_group.is_valid_control("MSR::UNCORE_RATIO_LIMIT:MAX_RATIO"));
    EXPECT_FALSE(cwf_group.is_valid_signal("MSR::UNCORE_PERF_STATUS:FREQ"));
    // RAPL power/energy MSRs are TPMI on Clearwater Forest.
    EXPECT_FALSE(cwf_group.is_valid_signal("MSR::PKG_ENERGY_STATUS:ENERGY"));
    EXPECT_FALSE(cwf_group.is_valid_control("MSR::PKG_POWER_LIMIT:PL1_POWER_LIMIT"));
    EXPECT_FALSE(cwf_group.is_valid_signal("MSR::DRAM_ENERGY_STATUS:ENERGY"));
    EXPECT_FALSE(cwf_group.is_valid_signal("MSR::RAPL_POWER_UNIT:ENERGY"));
    // Core performance and turbo MSRs remain on the MSR interface.
    EXPECT_TRUE(cwf_group.is_valid_signal("MSR::PERF_STATUS:FREQ"));
    EXPECT_TRUE(cwf_group.is_valid_signal("MSR::TURBO_RATIO_LIMIT:MAX_RATIO_LIMIT_0"));
}

TEST_F(MSRIOGroupTest, dmr_drops_tpmi_msrs)
{
    // Diamond Rapids (Panther Cove, family 19) uses TPMI for RAPL power/energy
    // and uncore frequency just like Clearwater Forest, so it reuses the CWF
    // MSR set: the TPMI-replaced MSRs must not be exposed, while the retained
    // core performance, turbo and HWP MSRs remain available.
    auto cpuid_ptr = std::make_shared<MockCpuid>();
    EXPECT_CALL(*cpuid_ptr, cpuid()).WillRepeatedly(Return(MSRIOGroup::M_CPUID_DMR));
    EXPECT_CALL(*cpuid_ptr, rdt_info())
        .WillRepeatedly(Return(geopm::Cpuid::rdt_info_s{}));
    EXPECT_CALL(*cpuid_ptr, pmc_bit_width()).WillRepeatedly(Return(48));
    EXPECT_CALL(*cpuid_ptr, is_hwp_supported()).WillRepeatedly(Return(false));
    MSRIOGroup dmr_group(*m_topo, m_msrio, cpuid_ptr, nullptr);
    // Uncore frequency MSRs are TPMI on Diamond Rapids.
    EXPECT_FALSE(dmr_group.is_valid_signal("MSR::UNCORE_RATIO_LIMIT:MAX_RATIO"));
    EXPECT_FALSE(dmr_group.is_valid_control("MSR::UNCORE_RATIO_LIMIT:MAX_RATIO"));
    EXPECT_FALSE(dmr_group.is_valid_signal("MSR::UNCORE_PERF_STATUS:FREQ"));
    // RAPL power/energy MSRs are TPMI on Diamond Rapids.
    EXPECT_FALSE(dmr_group.is_valid_signal("MSR::PKG_ENERGY_STATUS:ENERGY"));
    EXPECT_FALSE(dmr_group.is_valid_control("MSR::PKG_POWER_LIMIT:PL1_POWER_LIMIT"));
    EXPECT_FALSE(dmr_group.is_valid_signal("MSR::DRAM_ENERGY_STATUS:ENERGY"));
    EXPECT_FALSE(dmr_group.is_valid_signal("MSR::RAPL_POWER_UNIT:ENERGY"));
    // Core performance and turbo MSRs remain on the MSR interface.
    EXPECT_TRUE(dmr_group.is_valid_signal("MSR::PERF_STATUS:FREQ"));
    EXPECT_TRUE(dmr_group.is_valid_signal("MSR::TURBO_RATIO_LIMIT:MAX_RATIO_LIMIT_0"));
}

TEST_F(MSRIOGroupTest, unknown_cpuid_uses_restrictive_fallback)
{
    // An unrecognized CPUID falls back to a restrictive MSR set that omits the
    // platform-specific RAPL power/energy and uncore frequency registers, so
    // writes to registers absent on the running silicon cannot fault. Core
    // performance and turbo MSRs remain available.
    auto cpuid_ptr = std::make_shared<MockCpuid>();
    EXPECT_CALL(*cpuid_ptr, cpuid()).WillRepeatedly(Return(0x9999));
    EXPECT_CALL(*cpuid_ptr, rdt_info())
        .WillRepeatedly(Return(geopm::Cpuid::rdt_info_s{}));
    EXPECT_CALL(*cpuid_ptr, pmc_bit_width()).WillRepeatedly(Return(48));
    EXPECT_CALL(*cpuid_ptr, is_hwp_supported()).WillRepeatedly(Return(false));
    MSRIOGroup fallback_group(*m_topo, m_msrio, cpuid_ptr, nullptr);
    EXPECT_FALSE(fallback_group.is_valid_signal("MSR::UNCORE_RATIO_LIMIT:MAX_RATIO"));
    EXPECT_FALSE(fallback_group.is_valid_control("MSR::UNCORE_RATIO_LIMIT:MAX_RATIO"));
    EXPECT_FALSE(fallback_group.is_valid_signal("MSR::UNCORE_PERF_STATUS:FREQ"));
    EXPECT_FALSE(fallback_group.is_valid_signal("MSR::PKG_ENERGY_STATUS:ENERGY"));
    EXPECT_FALSE(fallback_group.is_valid_control("MSR::PKG_POWER_LIMIT:PL1_POWER_LIMIT"));
    EXPECT_FALSE(fallback_group.is_valid_signal("MSR::DRAM_ENERGY_STATUS:ENERGY"));
    EXPECT_FALSE(fallback_group.is_valid_signal("MSR::RAPL_POWER_UNIT:ENERGY"));
    EXPECT_TRUE(fallback_group.is_valid_signal("MSR::PERF_STATUS:FREQ"));
    EXPECT_TRUE(fallback_group.is_valid_signal("MSR::TURBO_RATIO_LIMIT:MAX_RATIO_LIMIT_0"));
}

TEST_F(MSRIOGroupTest, valid_signal_names)
{
    std::vector<std::string> signal_aliases;

    //// energy signals
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::PKG_ENERGY_STATUS:ENERGY"));
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::DRAM_ENERGY_STATUS:ENERGY"));
    signal_aliases.push_back("CPU_ENERGY");
    signal_aliases.push_back("DRAM_ENERGY");

    //// counters
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::FIXED_CTR0:INST_RETIRED_ANY"));
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::FIXED_CTR1:CPU_CLK_UNHALTED_THREAD"));
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::FIXED_CTR2:CPU_CLK_UNHALTED_REF_TSC"));
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::TIME_STAMP_COUNTER:TIMESTAMP_COUNT"));
    signal_aliases.push_back("CPU_INSTRUCTIONS_RETIRED");
    signal_aliases.push_back("CPU_CYCLES_THREAD");
    signal_aliases.push_back("CPU_CYCLES_REFERENCE");
    signal_aliases.push_back("CPU_TIMESTAMP_COUNTER");

    //// frequency signals
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::PERF_STATUS:FREQ"));
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::TURBO_RATIO_LIMIT:MAX_RATIO_LIMIT_0"));
    signal_aliases.push_back("CPU_FREQUENCY_STATUS");
    signal_aliases.push_back("CPU_FREQUENCY_MAX_AVAIL");
    // note: CPU_FREQUENCY_MIN_AVAIL and CPU_FREQUENCY_STICKER come from CpuinfoIOGroup.

    //// temperature signals
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::TEMPERATURE_TARGET:PROCHOT_MIN"));
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::THERM_STATUS:DIGITAL_READOUT"));
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::PACKAGE_THERM_STATUS:DIGITAL_READOUT"));
    signal_aliases.push_back("CPU_CORE_TEMPERATURE");
    signal_aliases.push_back("CPU_PACKAGE_TEMPERATURE");

    //// power signals
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::PKG_POWER_INFO:MIN_POWER"));
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::PKG_POWER_INFO:MAX_POWER"));
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::PKG_POWER_INFO:THERMAL_SPEC_POWER"));
    signal_aliases.push_back("CPU_POWER_MIN_AVAIL");
    signal_aliases.push_back("CPU_POWER_MAX_AVAIL");
    signal_aliases.push_back("CPU_POWER_LIMIT_DEFAULT");
    signal_aliases.push_back("CPU_POWER");
    signal_aliases.push_back("DRAM_POWER");

    //// scalability signals
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::PPERF:PCNT"));
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::CPU_SCALABILITY_RATIO"));

    auto signal_names = m_msrio_group->signal_names();
    for (const auto &name : signal_aliases) {
        // check names appear in signal_names
        EXPECT_TRUE(signal_names.find(name) != signal_names.end()) << name;
    }
    for (const auto &name : signal_names) {
        // check signal names are valid
        EXPECT_TRUE(m_msrio_group->is_valid_signal(name)) << name;
        // check that there is some non-empty description
        EXPECT_FALSE(m_msrio_group->signal_description(name).empty()) << name;
        // check that signals have a valid behavior enum
        EXPECT_LT(-1, m_msrio_group->signal_behavior(name)) << name;
    }
}

TEST_F(MSRIOGroupTest, valid_signal_domains)
{
    // energy
    EXPECT_EQ(GEOPM_DOMAIN_PACKAGE, m_msrio_group->signal_domain_type("CPU_ENERGY"));
    EXPECT_EQ(GEOPM_DOMAIN_PACKAGE, m_msrio_group->signal_domain_type("DRAM_ENERGY"));

    // counter
    EXPECT_EQ(GEOPM_DOMAIN_CPU, m_msrio_group->signal_domain_type("CPU_INSTRUCTIONS_RETIRED"));
    EXPECT_EQ(GEOPM_DOMAIN_CPU, m_msrio_group->signal_domain_type("CPU_CYCLES_THREAD"));
    EXPECT_EQ(GEOPM_DOMAIN_CPU, m_msrio_group->signal_domain_type("CPU_CYCLES_REFERENCE"));
    EXPECT_EQ(GEOPM_DOMAIN_CPU, m_msrio_group->signal_domain_type("CPU_TIMESTAMP_COUNTER"));

    // frequency
    EXPECT_EQ(GEOPM_DOMAIN_CPU, m_msrio_group->signal_domain_type("CPU_FREQUENCY_STATUS"));
    EXPECT_EQ(GEOPM_DOMAIN_PACKAGE, m_msrio_group->signal_domain_type("CPU_FREQUENCY_MAX_AVAIL"));

    // temperature
    EXPECT_EQ(GEOPM_DOMAIN_CORE,
              m_msrio_group->signal_domain_type("CPU_CORE_TEMPERATURE"));
    EXPECT_EQ(GEOPM_DOMAIN_PACKAGE,
              m_msrio_group->signal_domain_type("CPU_PACKAGE_TEMPERATURE"));

    // power
    EXPECT_EQ(GEOPM_DOMAIN_PACKAGE,
              m_msrio_group->signal_domain_type("CPU_POWER_MIN_AVAIL"));
    EXPECT_EQ(GEOPM_DOMAIN_PACKAGE,
              m_msrio_group->signal_domain_type("CPU_POWER_MAX_AVAIL"));
    EXPECT_EQ(GEOPM_DOMAIN_PACKAGE,
              m_msrio_group->signal_domain_type("CPU_POWER_LIMIT_DEFAULT"));
    EXPECT_EQ(GEOPM_DOMAIN_PACKAGE,
              m_msrio_group->signal_domain_type("CPU_POWER"));
    EXPECT_EQ(GEOPM_DOMAIN_PACKAGE,
              m_msrio_group->signal_domain_type("DRAM_POWER"));

    // scalability
    EXPECT_EQ(GEOPM_DOMAIN_CPU,
            m_msrio_group->signal_domain_type("MSR::PPERF:PCNT"));
    EXPECT_EQ(GEOPM_DOMAIN_CPU,
            m_msrio_group->signal_domain_type("MSR::CPU_SCALABILITY_RATIO"));

}

TEST_F(MSRIOGroupTest, valid_signal_aggregation)
{
    std::function<double(const std::vector<double> &)> func;

    // energy
    func = m_msrio_group->agg_function("CPU_ENERGY");
    EXPECT_TRUE(is_agg_sum(func));
    func = m_msrio_group->agg_function("DRAM_ENERGY");
    EXPECT_TRUE(is_agg_sum(func));

    // counter
    func = m_msrio_group->agg_function("CPU_INSTRUCTIONS_RETIRED");
    EXPECT_TRUE(is_agg_sum(func));
    func = m_msrio_group->agg_function("CPU_CYCLES_THREAD");
    EXPECT_TRUE(is_agg_sum(func));
    func = m_msrio_group->agg_function("CPU_CYCLES_REFERENCE");
    EXPECT_TRUE(is_agg_sum(func));
    /// @todo: what should this be?
    //func = m_msrio_group->agg_function("CPU_TIMESTAMP_COUNTER");
    //EXPECT_TRUE(is_agg_sum(func));

    // frequency
    func = m_msrio_group->agg_function("CPU_FREQUENCY_STATUS");
    EXPECT_TRUE(is_agg_average(func));
    /// @todo: what should this be?
    //func = m_msrio_group->agg_function("CPU_FREQUENCY_MAX_AVAIL");
    //EXPECT_TRUE(is_agg_expect_same(func));

    // temperature
    func = m_msrio_group->agg_function("CPU_CORE_TEMPERATURE");
    EXPECT_TRUE(is_agg_average(func));
    func = m_msrio_group->agg_function("CPU_PACKAGE_TEMPERATURE");
    EXPECT_TRUE(is_agg_average(func));

    // power
    // @todo: CPU_POWER and DRAM_POWER

    // @todo: what should this be?
    //func = m_msrio_group->agg_function("CPU_POWER_MIN_AVAIL");
    //EXPECT_TRUE(is_agg_expect_same(func));
    //func = m_msrio_group->agg_function("CPU_POWER_MAX_AVAIL");
    //EXPECT_TRUE(is_agg_expect_same(func));
    //func = m_msrio_group->agg_function("CPU_POWER_LIMIT_DEFAULT");
    //EXPECT_TRUE(is_agg_expect_same(func));
    func = m_msrio_group->agg_function("CPU_POWER");
    EXPECT_TRUE(is_agg_sum(func));
    func = m_msrio_group->agg_function("DRAM_POWER");
    EXPECT_TRUE(is_agg_sum(func));

    // scalability
    func = m_msrio_group->agg_function("MSR::APERF:ACNT");
    EXPECT_TRUE(is_agg_sum(func));
    func = m_msrio_group->agg_function("MSR::PPERF:PCNT");
    EXPECT_TRUE(is_agg_sum(func));

    func = m_msrio_group->agg_function("MSR::CPU_SCALABILITY_RATIO");
    EXPECT_TRUE(is_agg_average(func));

}

TEST_F(MSRIOGroupTest, valid_signal_format)
{
    std::function<std::string(double)> func;

    // most SI signals are printed as double
    std::vector<std::string> si_alias = {
        "CPU_ENERGY", "DRAM_ENERGY",
        "CPU_FREQUENCY_STATUS", "CPU_FREQUENCY_MAX_AVAIL",
        "CPU_CORE_TEMPERATURE", "CPU_PACKAGE_TEMPERATURE",
        "CPU_POWER_MIN_AVAIL", "CPU_POWER_MAX_AVAIL", "CPU_POWER_LIMIT_DEFAULT",
        "CPU_POWER", "DRAM_POWER"
    };
    for (const auto &name : si_alias) {
        func = m_msrio_group->format_function(name);
        EXPECT_TRUE(is_format_double(func));
    }

    // counter - no units, printed as integer
    std::vector<std::string> count_alias = {
        "CPU_INSTRUCTIONS_RETIRED",
        "CPU_CYCLES_THREAD",
        "CPU_CYCLES_REFERENCE"
    };
    for (const auto &name : count_alias) {
        func = m_msrio_group->format_function(name);
        EXPECT_TRUE(is_format_integer(func));
    }

    // raw MSRs printed in hex
    func = m_msrio_group->format_function("MSR::PERF_STATUS#");
    EXPECT_TRUE(is_format_raw64(func));

    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->format_function("INVALID"),
                               GEOPM_ERROR_INVALID, "not valid for MSRIOGroup");
}

TEST_F(MSRIOGroupTest, signal_error)
{
    // error cases for push_signal
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->push_signal("INVALID", GEOPM_DOMAIN_CPU, 0),
                               GEOPM_ERROR_INVALID, "signal name \"INVALID\" not found");
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->push_signal("MSR::PERF_STATUS:FREQ", GEOPM_DOMAIN_CPU, -1),
                               GEOPM_ERROR_INVALID, "domain_idx out of range");
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->push_signal("MSR::PERF_STATUS:FREQ", GEOPM_DOMAIN_CPU, 9000),
                               GEOPM_ERROR_INVALID, "domain_idx out of range");

    // sample
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->sample(-1), GEOPM_ERROR_INVALID, "signal_idx out of range");
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->sample(22), GEOPM_ERROR_INVALID, "signal_idx out of range");

    // read_signal
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->read_signal("INVALID", GEOPM_DOMAIN_CPU, 0),
                               GEOPM_ERROR_INVALID, "signal name \"INVALID\" not found");
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->read_signal("MSR::PERF_STATUS:FREQ", GEOPM_DOMAIN_CPU, -1),
                               GEOPM_ERROR_INVALID, "domain_idx out of range");
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->read_signal("MSR::PERF_STATUS:FREQ", GEOPM_DOMAIN_CPU, 9000),
                               GEOPM_ERROR_INVALID, "domain_idx out of range");
}

TEST_F(MSRIOGroupTest, push_signal)
{
    EXPECT_TRUE(m_msrio_group->is_valid_signal("MSR::PERF_STATUS:FREQ"));
    EXPECT_FALSE(m_msrio_group->is_valid_signal("INVALID"));
    EXPECT_EQ(GEOPM_DOMAIN_CPU, m_msrio_group->signal_domain_type("MSR::FIXED_CTR0:INST_RETIRED_ANY"));
    EXPECT_EQ(GEOPM_DOMAIN_INVALID, m_msrio_group->signal_domain_type("INVALID"));

    // index to memory location inside of MSRIO
    enum msrio_idx_e {
        PERF_STATUS_0,
        INST_RET_0,
        INST_RET_1
    };
    uint64_t perf_status_offset = 0x198;
    uint64_t inst_ret_offset = 0x309;
    EXPECT_CALL(*m_msrio, add_read(0, perf_status_offset))
        .WillOnce(Return(PERF_STATUS_0));
    EXPECT_CALL(*m_msrio, add_read(0, inst_ret_offset))
        .WillOnce(Return(INST_RET_0));
    EXPECT_CALL(*m_msrio, add_read(1, inst_ret_offset))
        .WillOnce(Return(INST_RET_1));

    // push valid signals
    int freq_idx_0 = m_msrio_group->push_signal("MSR::PERF_STATUS:FREQ", GEOPM_DOMAIN_CPU, 0);
    ASSERT_EQ(0, freq_idx_0);
    int inst_idx_0 = m_msrio_group->push_signal("MSR::FIXED_CTR0:INST_RETIRED_ANY",
                                                GEOPM_DOMAIN_CPU, 0);
    ASSERT_EQ(1, inst_idx_0);

    // pushing same signal gives same index
    int idx2 = m_msrio_group->push_signal("MSR::FIXED_CTR0:INST_RETIRED_ANY", GEOPM_DOMAIN_CPU, 0);
    EXPECT_EQ(inst_idx_0, idx2);

    // pushing signal alias gives same index
    int idx3 = m_msrio_group->push_signal("CPU_INSTRUCTIONS_RETIRED", GEOPM_DOMAIN_CPU, 0);
    EXPECT_EQ(inst_idx_0, idx3);

    // pushing same signal for another CPU gives different index
    int inst_idx_1 = m_msrio_group->push_signal("MSR::FIXED_CTR0:INST_RETIRED_ANY", GEOPM_DOMAIN_CPU, 1);
    EXPECT_NE(inst_idx_0, inst_idx_1);

    // all provided signals are valid
    EXPECT_NE(0u, m_msrio_group->signal_names().size());
    for (const auto &sig : m_msrio_group->signal_names()) {
        EXPECT_TRUE(m_msrio_group->is_valid_signal(sig));
    }
}

TEST_F(MSRIOGroupTest, sample)
{
    // index to memory location inside of MSRIO
    enum msrio_idx_e {
        PERF_STATUS_0,
        INST_RET_0,
        INST_RET_1
    };
    uint64_t perf_status_offset = 0x198;
    uint64_t inst_ret_offset = 0x309;
    EXPECT_CALL(*m_msrio, add_read(0, perf_status_offset))
        .WillOnce(Return(PERF_STATUS_0));
    EXPECT_CALL(*m_msrio, add_read(0, inst_ret_offset))
        .WillOnce(Return(INST_RET_0));
    EXPECT_CALL(*m_msrio, add_read(1, inst_ret_offset))
        .WillOnce(Return(INST_RET_1));
    int freq_idx_0 = m_msrio_group->push_signal("MSR::PERF_STATUS:FREQ", GEOPM_DOMAIN_CPU, 0);
    int inst_idx_0 = m_msrio_group->push_signal("MSR::FIXED_CTR0:INST_RETIRED_ANY",
                                                GEOPM_DOMAIN_CPU, 0);
    int inst_idx_1 = m_msrio_group->push_signal("MSR::FIXED_CTR0:INST_RETIRED_ANY",
                                                GEOPM_DOMAIN_CPU, 1);
    EXPECT_NE(freq_idx_0, inst_idx_0);
    EXPECT_NE(freq_idx_0, inst_idx_1);
    EXPECT_NE(inst_idx_0, inst_idx_1);

    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->sample(freq_idx_0),
                               GEOPM_ERROR_RUNTIME, "sample() called before signal was read");

    // first batch
    {
    EXPECT_CALL(*m_msrio, read_batch());
    m_msrio_group->read_batch();

    EXPECT_CALL(*m_msrio, sample(PERF_STATUS_0)).WillOnce(Return(0xB00));
    EXPECT_CALL(*m_msrio, sample(INST_RET_0)).WillOnce(Return(1234));
    EXPECT_CALL(*m_msrio, sample(INST_RET_1)).WillOnce(Return(5678));
    double freq_0 = m_msrio_group->sample(freq_idx_0);
    double inst_0 = m_msrio_group->sample(inst_idx_0);
    double inst_1 = m_msrio_group->sample(inst_idx_1);
    EXPECT_EQ(1.1e9, freq_0);
    EXPECT_EQ(1234, inst_0);
    EXPECT_EQ(5678, inst_1);
    }

    // sample again without read should get same value
    {
    EXPECT_CALL(*m_msrio, sample(PERF_STATUS_0)).WillOnce(Return(0xB00));
    EXPECT_CALL(*m_msrio, sample(INST_RET_0)).WillOnce(Return(1234));
    EXPECT_CALL(*m_msrio, sample(INST_RET_1)).WillOnce(Return(5678));
    double freq_0 = m_msrio_group->sample(freq_idx_0);
    double inst_0 = m_msrio_group->sample(inst_idx_0);
    double inst_1 = m_msrio_group->sample(inst_idx_1);
    EXPECT_EQ(1.1e9, freq_0);
    EXPECT_EQ(1234, inst_0);
    EXPECT_EQ(5678, inst_1);
    }

    // second batch
    {
    EXPECT_CALL(*m_msrio, read_batch());
    m_msrio_group->read_batch();

    EXPECT_CALL(*m_msrio, sample(PERF_STATUS_0)).WillOnce(Return(0xC00));
    EXPECT_CALL(*m_msrio, sample(INST_RET_0)).WillOnce(Return(87654));
    EXPECT_CALL(*m_msrio, sample(INST_RET_1)).WillOnce(Return(65432));
    double freq_0 = m_msrio_group->sample(freq_idx_0);
    double inst_0 = m_msrio_group->sample(inst_idx_0);
    double inst_1 = m_msrio_group->sample(inst_idx_1);
    EXPECT_EQ(1.2e9, freq_0);
    EXPECT_EQ(87654, inst_0);
    EXPECT_EQ(65432, inst_1);
    }

    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->push_signal("MSR::PERF_STATUS:FREQ", GEOPM_DOMAIN_CPU, 0),
                               GEOPM_ERROR_INVALID, "cannot push a signal after read_batch");
}

TEST_F(MSRIOGroupTest, sample_raw)
{
    uint64_t fixed_ctr_offset = 0x309;
    EXPECT_CALL(*m_msrio, add_read(0, fixed_ctr_offset)).WillOnce(Return(0));
    EXPECT_CALL(*m_msrio, add_read(1, fixed_ctr_offset)).WillOnce(Return(1));
    int inst_idx_0 = m_msrio_group->push_signal("MSR::FIXED_CTR0#",
                                                GEOPM_DOMAIN_CPU, 0);
    int inst_idx_1 = m_msrio_group->push_signal("MSR::FIXED_CTR0#",
                                                GEOPM_DOMAIN_CPU, 1);

    EXPECT_CALL(*m_msrio, read_batch());
    m_msrio_group->read_batch();

    EXPECT_CALL(*m_msrio, sample(0)).WillOnce(Return(0xB000D000F0001234));
    EXPECT_CALL(*m_msrio, sample(1)).WillOnce(Return(0xB000D000F0001235));
    uint64_t inst_0 = geopm_signal_to_field(m_msrio_group->sample(inst_idx_0));
    uint64_t inst_1 = geopm_signal_to_field(m_msrio_group->sample(inst_idx_1));
    EXPECT_EQ(0xB000D000F0001234, inst_0);
    EXPECT_EQ(0xB000D000F0001235, inst_1);
}

TEST_F(MSRIOGroupTest, read_signal_energy)
{
    uint64_t pkg_energy_offset = 0x611;
    uint64_t dram_energy_offset = 0x619;
    uint64_t value = 0;
    double result;

    value = 1638400;  // 61uJ units
    EXPECT_CALL(*m_msrio, read_msr(0, pkg_energy_offset)).WillOnce(Return(value));
    result = m_msrio_group->read_signal("CPU_ENERGY", GEOPM_DOMAIN_PACKAGE, 0);
    EXPECT_NEAR(100, result, 0.0001);

    value = 819200;  // 61uJ units
    EXPECT_CALL(*m_msrio, read_msr(0, dram_energy_offset)).WillOnce(Return(value));
    result = m_msrio_group->read_signal("DRAM_ENERGY", GEOPM_DOMAIN_PACKAGE, 0);
    EXPECT_NEAR(50, result, 0.0001);
}

TEST_F(MSRIOGroupTest, read_signal_counter)
{
    uint64_t tsc_offset = 0x10;
    uint64_t fixed0_offset = 0x309;
    uint64_t aperf_offset = 0xE8;
    uint64_t mperf_offset = 0xE7;
    double result;

    EXPECT_CALL(*m_msrio, read_msr(0, tsc_offset))
        .WillOnce(Return(11111))
        .WillOnce(Return(22222));
    result = m_msrio_group->read_signal("MSR::TIME_STAMP_COUNTER:TIMESTAMP_COUNT", GEOPM_DOMAIN_CPU, 0);
    EXPECT_EQ(11111, result);
    result = m_msrio_group->read_signal("CPU_TIMESTAMP_COUNTER", GEOPM_DOMAIN_CPU, 0);
    EXPECT_EQ(22222, result);

    EXPECT_CALL(*m_msrio, read_msr(0, fixed0_offset))
        .WillOnce(Return(7777))
        .WillOnce(Return(8888));
    result = m_msrio_group->read_signal("MSR::FIXED_CTR0:INST_RETIRED_ANY", GEOPM_DOMAIN_CPU, 0);
    EXPECT_EQ(7777, result);
    result = m_msrio_group->read_signal("CPU_INSTRUCTIONS_RETIRED", GEOPM_DOMAIN_CPU, 0);
    EXPECT_EQ(8888, result);

    EXPECT_CALL(*m_msrio, read_msr(0, aperf_offset))
        .WillOnce(Return(33333))
        .WillOnce(Return(44444));
    result = m_msrio_group->read_signal("MSR::APERF:ACNT", GEOPM_DOMAIN_CPU, 0);
    EXPECT_EQ(33333, result);
    result = m_msrio_group->read_signal("CPU_CYCLES_THREAD", GEOPM_DOMAIN_CPU, 0);
    EXPECT_EQ(44444, result);

    EXPECT_CALL(*m_msrio, read_msr(0, mperf_offset))
        .WillOnce(Return(55555))
        .WillOnce(Return(66666));
    result = m_msrio_group->read_signal("MSR::MPERF:MCNT", GEOPM_DOMAIN_CPU, 0);
    EXPECT_EQ(55555, result);
    result = m_msrio_group->read_signal("CPU_CYCLES_REFERENCE", GEOPM_DOMAIN_CPU, 0);
    EXPECT_EQ(66666, result);
}

TEST_F(MSRIOGroupTest, read_signal_frequency)
{
    uint64_t status_offset = 0x198;
    uint64_t limit_offset = 0x1ad;
    double result;

    EXPECT_CALL(*m_msrio, read_msr(0, status_offset))
        .WillOnce(Return(0xD00))  // 100MHz units, field 15:8
        .WillOnce(Return(0xE00));
    result = m_msrio_group->read_signal("MSR::PERF_STATUS:FREQ", GEOPM_DOMAIN_CPU, 0);
    EXPECT_EQ(1.3e9, result);
    result = m_msrio_group->read_signal("CPU_FREQUENCY_STATUS", GEOPM_DOMAIN_CPU, 0);
    EXPECT_EQ(1.4e9, result);

    // For SKX: MSR::TURBO_RATIO_LIMIT:MAX_RATIO_LIMIT_0 0:7
    EXPECT_CALL(*m_msrio, read_msr(0, limit_offset))
        .WillOnce(Return(0xF));
    result = m_msrio_group->read_signal("CPU_FREQUENCY_MAX_AVAIL", GEOPM_DOMAIN_PACKAGE, 0);
    EXPECT_EQ(1.5e9, result);
}

TEST_F(MSRIOGroupTest, read_signal_temperature)
{
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::TEMPERATURE_TARGET:PROCHOT_MIN"));
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::THERM_STATUS:DIGITAL_READOUT"));
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::PACKAGE_THERM_STATUS:DIGITAL_READOUT"));

    uint64_t prochot_msr = 0x1A2;
    int prochot_begin = 16;
    int prochot_val = 98;
    uint64_t value = prochot_val << prochot_begin;
    EXPECT_CALL(*m_msrio, read_msr(0, prochot_msr))
        .Times(2) // used by both core and package temperature
        .WillRepeatedly(Return(value));

    uint64_t readout_msr = 0x19C;
    int readout_begin = 16;
    int readout_val = 66;
    value = readout_val << readout_begin;
    EXPECT_CALL(*m_msrio, read_msr(0, readout_msr))
        .WillOnce(Return(value));
    // temperature is (PROCHOT_MIN - DIGITAL_READOUT)
    double exp_temp = prochot_val - readout_val;
    EXPECT_NEAR(exp_temp, m_msrio_group->read_signal("CPU_CORE_TEMPERATURE", GEOPM_DOMAIN_CORE, 0), 0.001);

    readout_val = 55;
    exp_temp = prochot_val - readout_val;
    uint64_t pkg_readout_msr = 0x1B1;
    int pkg_readout_begin = 16;
    value = readout_val << pkg_readout_begin;
    EXPECT_CALL(*m_msrio, read_msr(0, pkg_readout_msr))
        .WillOnce(Return(value));
    EXPECT_NEAR(exp_temp, m_msrio_group->read_signal("CPU_PACKAGE_TEMPERATURE", GEOPM_DOMAIN_PACKAGE, 0), 0.001);
}

TEST_F(MSRIOGroupTest, read_signal_power)
{
    uint64_t info_offset = 0x614;
    double result;

    // power limits - 1/8W units
    EXPECT_CALL(*m_msrio, read_msr(0, info_offset))
        .WillOnce(Return(0x258))  // TDP in 14:0
        .WillOnce(Return(0x262))
        .WillOnce(Return(0x1920000)) // min in 30:16
        .WillOnce(Return(0x3210000))
        .WillOnce(Return(0x64400000000))  // max in 46:32
        .WillOnce(Return(0x64B00000000));

    result = m_msrio_group->read_signal("MSR::PKG_POWER_INFO:THERMAL_SPEC_POWER", GEOPM_DOMAIN_PACKAGE, 0);
    EXPECT_EQ(75, result);
    result = m_msrio_group->read_signal("CPU_POWER_LIMIT_DEFAULT", GEOPM_DOMAIN_PACKAGE, 0);
    EXPECT_EQ(76.25, result);

    result = m_msrio_group->read_signal("MSR::PKG_POWER_INFO:MIN_POWER", GEOPM_DOMAIN_PACKAGE, 0);
    EXPECT_EQ(50.25, result);
    result = m_msrio_group->read_signal("CPU_POWER_MIN_AVAIL", GEOPM_DOMAIN_PACKAGE, 0);
    EXPECT_EQ(100.125, result);

    result = m_msrio_group->read_signal("MSR::PKG_POWER_INFO:MAX_POWER", GEOPM_DOMAIN_PACKAGE, 0);
    EXPECT_EQ(200.5, result);
    result = m_msrio_group->read_signal("CPU_POWER_MAX_AVAIL", GEOPM_DOMAIN_PACKAGE, 0);
    EXPECT_EQ(201.375, result);
}

TEST_F(MSRIOGroupTest, read_signal_min_power_zero)
{
    uint64_t info_offset = 0x614;

    // The platform reports a minimum power of zero and a TDP of 500 W (4000
    // in 14:0, 1/8 W units).  The alias reports 50% of the TDP, and the
    // register field still reports what the platform said.
    EXPECT_CALL(*m_msrio, read_msr(0, info_offset))
        .WillRepeatedly(Return(0xFA0));

    EXPECT_EQ(0, m_msrio_group->read_signal("MSR::PKG_POWER_INFO:MIN_POWER", GEOPM_DOMAIN_PACKAGE, 0));
    EXPECT_EQ(500, m_msrio_group->read_signal("CPU_POWER_LIMIT_DEFAULT", GEOPM_DOMAIN_PACKAGE, 0));
    EXPECT_EQ(250, m_msrio_group->read_signal("CPU_POWER_MIN_AVAIL", GEOPM_DOMAIN_PACKAGE, 0));
}

TEST_F(MSRIOGroupTest, read_signal_min_power_nonzero)
{
    uint64_t info_offset = 0x614;

    // The platform reports a minimum power of 100 W (800 in 30:16) and a TDP
    // of 500 W.  The minimum is not replaced, and the TDP is not read.
    EXPECT_CALL(*m_msrio, read_msr(0, info_offset))
        .WillOnce(Return(0x3200FA0));

    EXPECT_EQ(100, m_msrio_group->read_signal("CPU_POWER_MIN_AVAIL", GEOPM_DOMAIN_PACKAGE, 0));
}

TEST_F(MSRIOGroupTest, read_signal_min_power_zero_without_tdp)
{
    uint64_t info_offset = 0x614;

    // With no TDP there is nothing to take a fraction of.
    EXPECT_CALL(*m_msrio, read_msr(0, info_offset))
        .WillRepeatedly(Return(0));

    EXPECT_EQ(0, m_msrio_group->read_signal("CPU_POWER_MIN_AVAIL", GEOPM_DOMAIN_PACKAGE, 0));
}

TEST_F(MSRIOGroupTest, sample_min_power)
{
    // index to memory location inside of MSRIO
    enum msrio_idx_e {
        INFO_0
    };
    uint64_t info_offset = 0x614;
    EXPECT_CALL(*m_msrio, add_read(0, info_offset))
        .WillOnce(Return(INFO_0));

    int min_idx = m_msrio_group->push_signal("CPU_POWER_MIN_AVAIL", GEOPM_DOMAIN_PACKAGE, 0);
    EXPECT_GE(min_idx, 0);

    EXPECT_CALL(*m_msrio, read_batch());
    m_msrio_group->read_batch();

    // minimum power of zero: the TDP is sampled to find the fallback
    EXPECT_CALL(*m_msrio, sample(INFO_0)).Times(2)
        .WillRepeatedly(Return(0xFA0));
    EXPECT_EQ(250, m_msrio_group->sample(min_idx));

    // minimum power from the platform: the TDP is not sampled
    EXPECT_CALL(*m_msrio, sample(INFO_0))
        .WillOnce(Return(0x3200FA0));
    EXPECT_EQ(100, m_msrio_group->sample(min_idx));
}

TEST_F(MSRIOGroupTest, min_power_signal_properties)
{
    // Only the alias describes the fallback.  The register field is raw.
    std::string alias_desc = m_msrio_group->signal_description("CPU_POWER_MIN_AVAIL");
    EXPECT_THAT(alias_desc, testing::HasSubstr("reports a minimum of 0, 50% of the thermal design power "
                                               "(CPU_POWER_LIMIT_DEFAULT) is reported instead"));
    EXPECT_THAT(alias_desc, testing::HasSubstr("alias_for: MSR::PKG_POWER_INFO:MIN_POWER"));
    std::string field_desc = m_msrio_group->signal_description("MSR::PKG_POWER_INFO:MIN_POWER");
    EXPECT_THAT(field_desc, testing::Not(testing::HasSubstr("50%")));

    // The board value is the sum of the package values.
    auto func = m_msrio_group->agg_function("CPU_POWER_MIN_AVAIL");
    EXPECT_TRUE(is_agg_sum(func));
}

TEST_F(MSRIOGroupTest, read_signal_min_power_zero_per_package)
{
    uint64_t info_offset = 0x614;

    // Neither package reports a minimum power.  The TDP is 500 W (4000 in
    // 14:0, 1/8 W units) for package 0 and 300 W (2400) for package 1, whose
    // first CPU is 2.
    EXPECT_CALL(*m_msrio, read_msr(0, info_offset))
        .WillRepeatedly(Return(0xFA0));
    EXPECT_CALL(*m_msrio, read_msr(2, info_offset))
        .WillRepeatedly(Return(0x960));

    // Each package falls back to its own TDP, and the board value is their sum.
    const double package_0 = m_msrio_group->read_signal("CPU_POWER_MIN_AVAIL", GEOPM_DOMAIN_PACKAGE, 0);
    const double package_1 = m_msrio_group->read_signal("CPU_POWER_MIN_AVAIL", GEOPM_DOMAIN_PACKAGE, 1);
    EXPECT_EQ(250, package_0);
    EXPECT_EQ(150, package_1);
    auto func = m_msrio_group->agg_function("CPU_POWER_MIN_AVAIL");
    EXPECT_EQ(400, func({package_0, package_1}));
}

TEST_F(MSRIOGroupTest, gnr_min_power_falls_back_to_tdp)
{
    // Granite Rapids reports a minimum power of zero.  Sierra Forest shares
    // its MSR set.
    EXPECT_CALL(*m_msrio, read_msr(0, 0x614))
        .WillRepeatedly(Return(0xFA0));
    for (auto id : {MSRIOGroup::M_CPUID_GNRSP, MSRIOGroup::M_CPUID_GNRAP,
                    MSRIOGroup::M_CPUID_SRF}) {
        auto cpuid_ptr = std::make_shared<MockCpuid>();
        EXPECT_CALL(*cpuid_ptr, cpuid()).WillRepeatedly(Return(id));
        EXPECT_CALL(*cpuid_ptr, rdt_info())
            .WillRepeatedly(Return(geopm::Cpuid::rdt_info_s{}));
        EXPECT_CALL(*cpuid_ptr, pmc_bit_width()).WillRepeatedly(Return(48));
        EXPECT_CALL(*cpuid_ptr, is_hwp_supported()).WillRepeatedly(Return(false));
        MSRIOGroup gnr_group(*m_topo, m_msrio, cpuid_ptr, nullptr);
        EXPECT_EQ(0, gnr_group.read_signal("MSR::PKG_POWER_INFO:MIN_POWER", GEOPM_DOMAIN_PACKAGE, 0)) << id;
        EXPECT_EQ(250, gnr_group.read_signal("CPU_POWER_MIN_AVAIL", GEOPM_DOMAIN_PACKAGE, 0)) << id;
    }
}

TEST_F(MSRIOGroupTest, min_power_signal_requires_min_field)
{
    // Platforms that moved RAPL to TPMI have no minimum power field.  There
    // is nothing to report, so the signal is not made up from the TDP.
    for (auto id : {MSRIOGroup::M_CPUID_CWF, MSRIOGroup::M_CPUID_DMR}) {
        auto cpuid_ptr = std::make_shared<MockCpuid>();
        EXPECT_CALL(*cpuid_ptr, cpuid()).WillRepeatedly(Return(id));
        EXPECT_CALL(*cpuid_ptr, rdt_info())
            .WillRepeatedly(Return(geopm::Cpuid::rdt_info_s{}));
        EXPECT_CALL(*cpuid_ptr, pmc_bit_width()).WillRepeatedly(Return(48));
        EXPECT_CALL(*cpuid_ptr, is_hwp_supported()).WillRepeatedly(Return(false));
        MSRIOGroup tpmi_group(*m_topo, m_msrio, cpuid_ptr, nullptr);
        EXPECT_FALSE(tpmi_group.is_valid_signal("MSR::PKG_POWER_INFO:MIN_POWER")) << id;
        EXPECT_FALSE(tpmi_group.is_valid_signal("CPU_POWER_MIN_AVAIL")) << id;
    }
}

TEST_F(MSRIOGroupTest, read_signal_scalability)
{
    GEOPM_TEST_EXTENDED("Requires accurate timing");

    uint64_t pcnt_offset = 0x64e;
    uint64_t acnt_offset = 0xe8;
    double result;

    // power limits - 1/8W units
    EXPECT_CALL(*m_msrio, read_msr(0, pcnt_offset))
        .WillOnce(Return(0x58));

    result = m_msrio_group->read_signal("MSR::PPERF:PCNT", GEOPM_DOMAIN_CPU, 0);
    EXPECT_EQ(0x58, result);

    EXPECT_CALL(*m_msrio, read_msr(0, acnt_offset))
        .WillOnce(Return(0x58));

    result = m_msrio_group->read_signal("MSR::APERF:ACNT", GEOPM_DOMAIN_CPU, 0);
    EXPECT_EQ(0x58, result);

    std::vector<uint64_t> cnt {0x0, 0x100, 0x200, 0x300, 0x400, 0x500, 0x600, 0x700};
    for (uint64_t div = 1; div <= 10; ++div) {
        //The CPU Scalability signal calls the rate signals, which are using 4 samples
        EXPECT_CALL(*m_msrio, read_msr(0, acnt_offset))
            .WillOnce(Return(cnt.at(0)))
            .WillOnce(Return(cnt.at(1)))
            .WillOnce(Return(cnt.at(2)))
            .WillOnce(Return(cnt.at(3)))
            .WillOnce(Return(cnt.at(4)))
            .WillOnce(Return(cnt.at(5)))
            .WillOnce(Return(cnt.at(6)))
            .WillOnce(Return(cnt.at(7)));

        //The CPU Scalability signal calls the rate signals, which are using 4 samples
        EXPECT_CALL(*m_msrio, read_msr(0, pcnt_offset))
            .WillOnce(Return(cnt.at(0)/div))
            .WillOnce(Return(cnt.at(1)/div))
            .WillOnce(Return(cnt.at(2)/div))
            .WillOnce(Return(cnt.at(3)/div))
            .WillOnce(Return(cnt.at(4)/div))
            .WillOnce(Return(cnt.at(5)/div))
            .WillOnce(Return(cnt.at(6)/div))
            .WillOnce(Return(cnt.at(7)/div));

        result = m_msrio_group->read_signal("MSR::CPU_SCALABILITY_RATIO", GEOPM_DOMAIN_CPU, 0);
        EXPECT_NEAR(1.00/(double)div, result, 0.02);
    }
}

TEST_F(MSRIOGroupTest, push_signal_temperature)
{
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::TEMPERATURE_TARGET:PROCHOT_MIN"));
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::THERM_STATUS:DIGITAL_READOUT"));
    ASSERT_TRUE(m_msrio_group->is_valid_signal("MSR::PACKAGE_THERM_STATUS:DIGITAL_READOUT"));

    // index to memory location inside of MSRIO
    enum msrio_idx_e {
        PROCHOT_0,
        CORE_READOUT_0,
        PKG_READOUT_0
    };
    uint64_t prochot_msr = 0x1A2;
    uint64_t core_readout_msr = 0x19C;
    uint64_t pkg_readout_msr = 0x1B1;
    EXPECT_CALL(*m_msrio, add_read(0, prochot_msr))
        .WillOnce(Return(PROCHOT_0));
    EXPECT_CALL(*m_msrio, add_read(0, core_readout_msr))
        .WillOnce(Return(CORE_READOUT_0));
    EXPECT_CALL(*m_msrio, add_read(0, pkg_readout_msr))
        .WillOnce(Return(PKG_READOUT_0));

    int core_idx = m_msrio_group->push_signal("CPU_CORE_TEMPERATURE", GEOPM_DOMAIN_CORE, 0);
    int pkg_idx = m_msrio_group->push_signal("CPU_PACKAGE_TEMPERATURE", GEOPM_DOMAIN_PACKAGE, 0);
    EXPECT_GE(core_idx, 0);
    EXPECT_GE(pkg_idx, 0);

    EXPECT_CALL(*m_msrio, read_batch());
    m_msrio_group->read_batch();

    int prochot_val = 98;
    int prochot_begin = 16;
    uint64_t value = prochot_val << prochot_begin;
    EXPECT_CALL(*m_msrio, sample(PROCHOT_0)).Times(2)
        .WillRepeatedly(Return(value));

    int readout_val = 66;
    int readout_begin = 16;
    value = readout_val << readout_begin;
    EXPECT_CALL(*m_msrio, sample(CORE_READOUT_0))
        .WillOnce(Return(value));
    // temperature is (PROCHOT_MIN - DIGITAL_READOUT)
    double exp_temp = prochot_val - readout_val;
    EXPECT_NEAR(exp_temp, m_msrio_group->sample(core_idx), 0.001);

    readout_val = 55;
    int pkg_readout_begin = 16;
    value = readout_val << pkg_readout_begin;
    EXPECT_CALL(*m_msrio, sample(PKG_READOUT_0))
        .WillOnce(Return(value));
    exp_temp = prochot_val - readout_val;
    EXPECT_NEAR(exp_temp, m_msrio_group->sample(pkg_idx), 0.001);
}

TEST_F(MSRIOGroupTest, control_error)
{
    // error cases for push_control
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->push_control("INVALID", GEOPM_DOMAIN_CPU, 0),
                               GEOPM_ERROR_INVALID, "control name \"INVALID\" not found");
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->push_control("MSR::PERF_CTL:FREQ", GEOPM_DOMAIN_CORE, -1),
                               GEOPM_ERROR_INVALID, "domain_idx out of range");
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->push_control("MSR::PERF_CTL:FREQ", GEOPM_DOMAIN_CORE, 9000),
                               GEOPM_ERROR_INVALID, "domain_idx out of range");

    // adjust
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->adjust(-1, 0), GEOPM_ERROR_INVALID, "control_idx out of range");
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->adjust(22, 0), GEOPM_ERROR_INVALID, "control_idx out of range");

    // write_control
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->write_control("INVALID", GEOPM_DOMAIN_CPU, 0, 1e9),
                               GEOPM_ERROR_INVALID, "control name \"INVALID\" not found");
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->write_control("MSR::PERF_CTL:FREQ", GEOPM_DOMAIN_CORE, -1, 1e9),
                               GEOPM_ERROR_INVALID, "domain_idx out of range");
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->write_control("MSR::PERF_CTL:FREQ", GEOPM_DOMAIN_CORE, 9000, 1e9),
                               GEOPM_ERROR_INVALID, "domain_idx out of range");
}

TEST_F(MSRIOGroupTest, push_control)
{
    EXPECT_TRUE(m_msrio_group->is_valid_control("MSR::PERF_CTL:FREQ"));
    EXPECT_FALSE(m_msrio_group->is_valid_control("INVALID"));
    EXPECT_EQ(GEOPM_DOMAIN_CPU, m_msrio_group->control_domain_type("MSR::FIXED_CTR_CTRL:EN0_OS"));
    EXPECT_EQ(GEOPM_DOMAIN_INVALID, m_msrio_group->control_domain_type("INVALID"));

    // push valid controls
    uint64_t perf_ctl_offset = 0x199;
    EXPECT_CALL(*m_msrio, add_write(0, perf_ctl_offset));
    EXPECT_CALL(*m_msrio, add_write(4, perf_ctl_offset));
    EXPECT_CALL(*m_msrio, add_write(8, perf_ctl_offset));
    EXPECT_CALL(*m_msrio, add_write(12, perf_ctl_offset));
    int freq_idx_0 = m_msrio_group->push_control("MSR::PERF_CTL:FREQ", GEOPM_DOMAIN_CORE, 0);
    ASSERT_EQ(0, freq_idx_0);
    // pushing same control gives same index
    int idx2 = m_msrio_group->push_control("MSR::PERF_CTL:FREQ", GEOPM_DOMAIN_CORE, 0);
    EXPECT_EQ(freq_idx_0, idx2);

    // pushing alias gives same index
    int idx3 = m_msrio_group->push_control("CPU_FREQUENCY_MAX_CONTROL", GEOPM_DOMAIN_CORE, 0);
    EXPECT_EQ(freq_idx_0, idx3);

    uint64_t pl1_limit_offset = 0x610;
    // For the main power limit control and the enable bit control (called twice per CPU)
    EXPECT_CALL(*m_msrio, add_write(0, pl1_limit_offset)).Times(2);
    EXPECT_CALL(*m_msrio, add_write(4, pl1_limit_offset)).Times(2);
    EXPECT_CALL(*m_msrio, add_write(8, pl1_limit_offset)).Times(2);
    EXPECT_CALL(*m_msrio, add_write(12, pl1_limit_offset)).Times(2);
    EXPECT_CALL(*m_msrio, add_write(1, pl1_limit_offset)).Times(2);
    EXPECT_CALL(*m_msrio, add_write(5, pl1_limit_offset)).Times(2);
    EXPECT_CALL(*m_msrio, add_write(9, pl1_limit_offset)).Times(2);
    EXPECT_CALL(*m_msrio, add_write(13, pl1_limit_offset)).Times(2);
    // pushing power limit reads lock bit
    EXPECT_CALL(*m_msrio, read_msr(0, pl1_limit_offset));  // cpu 0 for pkg 0
    EXPECT_CALL(*m_msrio, read_msr(2, pl1_limit_offset));  // cpu 2 for pkg 1
    int power_idx = m_msrio_group->push_control("MSR::PKG_POWER_LIMIT:PL1_POWER_LIMIT", GEOPM_DOMAIN_PACKAGE, 0);
    ASSERT_EQ(1, power_idx);

    int power_idx1 = m_msrio_group->push_control("CPU_POWER_LIMIT_CONTROL",
                                                 GEOPM_DOMAIN_PACKAGE, 0);
    ASSERT_EQ(power_idx, power_idx1);

    // all provided controls are valid
    EXPECT_NE(0u, m_msrio_group->control_names().size());
    for (const auto &ctl : m_msrio_group->control_names()) {
        EXPECT_TRUE(m_msrio_group->is_valid_control(ctl));
    }
}

TEST_F(MSRIOGroupTest, adjust)
{
    // fake indices for MSRIO
    enum {
        PERF_CTL_0,
        PERF_CTL_1,
        PERF_CTL_2,
        PERF_CTL_3,
        PL1_LIMIT_0,
        PL1_LIMIT_1,
        PL1_LIMIT_2,
        PL1_LIMIT_3,
        PL1_LIMIT_4,
        PL1_LIMIT_5,
        PL1_LIMIT_6,
        PL1_LIMIT_7,
    };

    uint64_t perf_ctl_offset = 0x199;
    EXPECT_CALL(*m_msrio, add_write(0, perf_ctl_offset)).WillOnce(Return(PERF_CTL_0));
    EXPECT_CALL(*m_msrio, add_write(4, perf_ctl_offset)).WillOnce(Return(PERF_CTL_1));
    EXPECT_CALL(*m_msrio, add_write(8, perf_ctl_offset)).WillOnce(Return(PERF_CTL_2));
    EXPECT_CALL(*m_msrio, add_write(12, perf_ctl_offset)).WillOnce(Return(PERF_CTL_3));
    int freq_idx_0 = m_msrio_group->push_control("MSR::PERF_CTL:FREQ", GEOPM_DOMAIN_CORE, 0);
    uint64_t pl1_limit_offset = 0x610; // Times(2) below for the automatic handling of the limit-enable bit
    EXPECT_CALL(*m_msrio, add_write(0, pl1_limit_offset)).Times(2).WillRepeatedly(Return(PL1_LIMIT_0));
    EXPECT_CALL(*m_msrio, add_write(4, pl1_limit_offset)).Times(2).WillRepeatedly(Return(PL1_LIMIT_1));
    EXPECT_CALL(*m_msrio, add_write(8, pl1_limit_offset)).Times(2).WillRepeatedly(Return(PL1_LIMIT_2));
    EXPECT_CALL(*m_msrio, add_write(12, pl1_limit_offset)).Times(2).WillRepeatedly(Return(PL1_LIMIT_3));
    EXPECT_CALL(*m_msrio, add_write(1, pl1_limit_offset)).Times(2).WillRepeatedly(Return(PL1_LIMIT_4));
    EXPECT_CALL(*m_msrio, add_write(5, pl1_limit_offset)).Times(2).WillRepeatedly(Return(PL1_LIMIT_5));
    EXPECT_CALL(*m_msrio, add_write(9, pl1_limit_offset)).Times(2).WillRepeatedly(Return(PL1_LIMIT_6));
    EXPECT_CALL(*m_msrio, add_write(13, pl1_limit_offset)).Times(2).WillRepeatedly(Return(PL1_LIMIT_7));
    // pushing power limit reads lock bit
    // @todo: not getting called??
    //EXPECT_CALL(*m_msrio, read_msr(0, pl1_limit_offset));  // cpu 0 for pkg 0
    //EXPECT_CALL(*m_msrio, read_msr(2, pl1_limit_offset));  // cpu 2 for pkg 1
    int power_idx = m_msrio_group->push_control("MSR::PKG_POWER_LIMIT:PL1_POWER_LIMIT", GEOPM_DOMAIN_PACKAGE, 0);
    // Pushing controls without adjusting them is no longer an error:
    // write_batch() silently preserves the current platform value (no-op) for
    // any control that was pushed but never adjusted.
    EXPECT_CALL(*m_msrio, write_batch());
    EXPECT_NO_THROW(m_msrio_group->write_batch());

    uint64_t perf_ctl_mask = 0xFF00;
    uint64_t pl1_limit_mask = 0x7FFF;
    uint64_t pl1_limit_enable_mask = 0x8000;
    // Set frequency to 1 GHz, power to 100W
    uint64_t encoded_freq = 0xA00ULL;
    uint64_t encoded_power = 0x500ULL;
    uint64_t encoded_power_enable = 0x8000ULL;
    {
    // all CPUs on core 0
    EXPECT_CALL(*m_msrio, adjust(PERF_CTL_0, encoded_freq, perf_ctl_mask));
    EXPECT_CALL(*m_msrio, adjust(PERF_CTL_1, encoded_freq, perf_ctl_mask));
    EXPECT_CALL(*m_msrio, adjust(PERF_CTL_2, encoded_freq, perf_ctl_mask));
    EXPECT_CALL(*m_msrio, adjust(PERF_CTL_3, encoded_freq, perf_ctl_mask));
    // all CPUs on package 0
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_0, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_1, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_2, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_3, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_4, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_5, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_6, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_7, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_0, encoded_power, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_1, encoded_power, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_2, encoded_power, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_3, encoded_power, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_4, encoded_power, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_5, encoded_power, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_6, encoded_power, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_7, encoded_power, pl1_limit_mask));
    m_msrio_group->adjust(freq_idx_0, 1e9);
    m_msrio_group->adjust(power_idx, 160);

    EXPECT_CALL(*m_msrio, write_batch());
    m_msrio_group->write_batch();
    }

    // Calling adjust without calling write_batch() should not
    // change the platform.
    encoded_freq = 0x3200ULL;
    encoded_power = 0x640ULL;
    {
    EXPECT_CALL(*m_msrio, write_batch()).Times(0);

    // all CPUs on core 0
    EXPECT_CALL(*m_msrio, adjust(PERF_CTL_0, encoded_freq, perf_ctl_mask));
    EXPECT_CALL(*m_msrio, adjust(PERF_CTL_1, encoded_freq, perf_ctl_mask));
    EXPECT_CALL(*m_msrio, adjust(PERF_CTL_2, encoded_freq, perf_ctl_mask));
    EXPECT_CALL(*m_msrio, adjust(PERF_CTL_3, encoded_freq, perf_ctl_mask));
    // all CPUs on package 0
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_0, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_1, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_2, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_3, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_4, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_5, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_6, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_7, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_0, encoded_power, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_1, encoded_power, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_2, encoded_power, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_3, encoded_power, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_4, encoded_power, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_5, encoded_power, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_6, encoded_power, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_7, encoded_power, pl1_limit_mask));

    m_msrio_group->adjust(freq_idx_0, 5e9);
    m_msrio_group->adjust(power_idx, 200);
    }

    // Set frequency to 5 GHz, power to 200W
    {
    // all CPUs on core 0
    EXPECT_CALL(*m_msrio, adjust(PERF_CTL_0, encoded_freq, perf_ctl_mask));
    EXPECT_CALL(*m_msrio, adjust(PERF_CTL_1, encoded_freq, perf_ctl_mask));
    EXPECT_CALL(*m_msrio, adjust(PERF_CTL_2, encoded_freq, perf_ctl_mask));
    EXPECT_CALL(*m_msrio, adjust(PERF_CTL_3, encoded_freq, perf_ctl_mask));
    // all CPUs on package 0
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_0, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_1, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_2, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_3, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_4, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_5, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_6, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_7, encoded_power_enable, pl1_limit_enable_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_0, encoded_power, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_1, encoded_power, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_2, encoded_power, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_3, encoded_power, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_4, encoded_power, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_5, encoded_power, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_6, encoded_power, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_7, encoded_power, pl1_limit_mask));
    m_msrio_group->adjust(freq_idx_0, 5e9);
    m_msrio_group->adjust(power_idx, 200);

    EXPECT_CALL(*m_msrio, write_batch());
    m_msrio_group->write_batch();
    }

    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->push_control("INVALID", GEOPM_DOMAIN_CPU, 0),
                               GEOPM_ERROR_INVALID, "cannot push a control after read_batch() or adjust()");
}

TEST_F(MSRIOGroupTest, write_control)
{
    // Set frequency to 3 GHz immediately
    uint64_t perf_ctl_offset = 0x199;
    uint64_t perf_ctl_mask = 0xFF00;
    // all CPUs on core 0
    {
    EXPECT_CALL(*m_msrio, write_msr(0, perf_ctl_offset, 0x1E00ULL, perf_ctl_mask));
    EXPECT_CALL(*m_msrio, write_msr(4, perf_ctl_offset, 0x1E00ULL, perf_ctl_mask));
    EXPECT_CALL(*m_msrio, write_msr(8, perf_ctl_offset, 0x1E00ULL, perf_ctl_mask));
    EXPECT_CALL(*m_msrio, write_msr(12, perf_ctl_offset, 0x1E00ULL, perf_ctl_mask));
    m_msrio_group->write_control("MSR::PERF_CTL:FREQ", GEOPM_DOMAIN_CORE, 0, 3e9);
    }

    // all CPUs on core 1
    {
    EXPECT_CALL(*m_msrio, write_msr(1, perf_ctl_offset, 0x1E00ULL, perf_ctl_mask));
    EXPECT_CALL(*m_msrio, write_msr(5, perf_ctl_offset, 0x1E00ULL, perf_ctl_mask));
    EXPECT_CALL(*m_msrio, write_msr(9, perf_ctl_offset, 0x1E00ULL, perf_ctl_mask));
    EXPECT_CALL(*m_msrio, write_msr(13, perf_ctl_offset, 0x1E00ULL, perf_ctl_mask));
    m_msrio_group->write_control("MSR::PERF_CTL:FREQ", GEOPM_DOMAIN_CORE, 1, 3e9);
    }

    // Set power limit to 300 W
    {
    uint64_t pl1_limit_offset = 0x610;
    uint64_t pl1_limit_mask = 0x7FFF;
    // all CPUs on package 0
    EXPECT_CALL(*m_msrio, write_msr(0, pl1_limit_offset, 0x960ULL, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, write_msr(4, pl1_limit_offset, 0x960ULL, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, write_msr(8, pl1_limit_offset, 0x960ULL, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, write_msr(12, pl1_limit_offset, 0x960ULL, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, write_msr(1, pl1_limit_offset, 0x960ULL, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, write_msr(5, pl1_limit_offset, 0x960ULL, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, write_msr(9, pl1_limit_offset, 0x960ULL, pl1_limit_mask));
    EXPECT_CALL(*m_msrio, write_msr(13, pl1_limit_offset, 0x960ULL, pl1_limit_mask));
    m_msrio_group->write_control("MSR::PKG_POWER_LIMIT:PL1_POWER_LIMIT", GEOPM_DOMAIN_PACKAGE, 0, 300);
    }

    // Set uncore frequency to 1.5GHz
    {
    uint64_t uncore_ratio_offset = 0x620;
    uint64_t uncore_min_mask = 0x7F00;
    uint64_t uncore_max_mask = 0x7F;
    // all CPUs on package 0
    EXPECT_CALL(*m_msrio, write_msr(0, uncore_ratio_offset, 0xF00ULL, uncore_min_mask));
    EXPECT_CALL(*m_msrio, write_msr(4, uncore_ratio_offset, 0xF00ULL, uncore_min_mask));
    EXPECT_CALL(*m_msrio, write_msr(8, uncore_ratio_offset, 0xF00ULL, uncore_min_mask));
    EXPECT_CALL(*m_msrio, write_msr(12, uncore_ratio_offset, 0xF00ULL, uncore_min_mask));
    EXPECT_CALL(*m_msrio, write_msr(1, uncore_ratio_offset, 0xF00ULL, uncore_min_mask));
    EXPECT_CALL(*m_msrio, write_msr(5, uncore_ratio_offset, 0xF00ULL, uncore_min_mask));
    EXPECT_CALL(*m_msrio, write_msr(9, uncore_ratio_offset, 0xF00ULL, uncore_min_mask));
    EXPECT_CALL(*m_msrio, write_msr(13, uncore_ratio_offset, 0xF00ULL, uncore_min_mask));
    m_msrio_group->write_control("MSR::UNCORE_RATIO_LIMIT:MIN_RATIO", GEOPM_DOMAIN_PACKAGE, 0, 1.5e9);
    EXPECT_CALL(*m_msrio, write_msr(0, uncore_ratio_offset, 0xFULL, uncore_max_mask));
    EXPECT_CALL(*m_msrio, write_msr(4, uncore_ratio_offset, 0xFULL, uncore_max_mask));
    EXPECT_CALL(*m_msrio, write_msr(8, uncore_ratio_offset, 0xFULL, uncore_max_mask));
    EXPECT_CALL(*m_msrio, write_msr(12, uncore_ratio_offset, 0xFULL, uncore_max_mask));
    EXPECT_CALL(*m_msrio, write_msr(1, uncore_ratio_offset, 0xFULL, uncore_max_mask));
    EXPECT_CALL(*m_msrio, write_msr(5, uncore_ratio_offset, 0xFULL, uncore_max_mask));
    EXPECT_CALL(*m_msrio, write_msr(9, uncore_ratio_offset, 0xFULL, uncore_max_mask));
    EXPECT_CALL(*m_msrio, write_msr(13, uncore_ratio_offset, 0xFULL, uncore_max_mask));
    m_msrio_group->write_control("MSR::UNCORE_RATIO_LIMIT:MAX_RATIO", GEOPM_DOMAIN_PACKAGE, 0, 1.5e9);
    }

}

TEST_F(MSRIOGroupTest, allowlist)
{
    std::vector<std::string> config_env_vars = {
        "GEOPM_PLUGIN_PATH", // TODO in a post 3.0 release: can remove this one
        "GEOPM_MSR_CONFIG_PATH",
    };
    for (const auto &config_env_var : config_env_vars) {
        SCOPED_TRACE(std::string("MSR config from ") + config_env_var); // For more informative test logs
        ScopedPluginPath scoped_plugin_path(config_env_var);
        char file_name[GEOPM_NAME_MAX] = __FILE__;
        std::ifstream file(std::string(dirname(file_name)) + "/legacy_allowlist.out");
        std::string line;
        uint64_t offset;
        uint64_t mask;
        std::string comment;
        std::map<uint64_t, uint64_t> legacy_map;
        std::map<uint64_t, uint64_t> curr_map;
        while (std::getline(file, line)) {
            if (line.compare(0, 1, "#") == 0) continue;
            std::string tmp;
            size_t sz;
            std::istringstream iss(line);
            iss >> tmp;
            offset = std::stoull(tmp, &sz, 16);
            iss >> tmp;
            mask = std::stoull(tmp, &sz, 16);
            iss >> comment;// #
            iss >> comment;// comment
            legacy_map[offset] = mask;
        }

        uint64_t user_added_offset = 0x123;
        {
            std::string contents = R"JSON({
                "msrs": {
                    "FAKE_MSR": {
                        "offset": "0x123",
                        "domain": "package",
                        "fields": {
                            "FIELD" : {
                                "begin_bit": 0,
                                "end_bit": 31,
                                "function": "overflow",
                                "units": "none",
                                "scalar": 1.0,
                                "behavior": "monotone",
                                "writeable": false,
                                "aggregation": "sum",
                                "description": "This is a test!"
                            }
                        }
                    }
                }
            }
            )JSON";
            scoped_plugin_path.write_file("msr_test.json", contents);
        }

        std::string allowlist = MSRIOGroup::msr_allowlist(MSRIOGroup::M_CPUID_SKX, *m_topo, m_msrio);
        std::istringstream iss(allowlist);
        std::getline(iss, line);// throw away title line
        while (std::getline(iss, line)) {
            std::string tmp;
            size_t sz;
            std::istringstream iss(line);
            iss >> tmp;
            offset = std::stoull(tmp, &sz, 16);
            iss >> tmp;
            mask = std::stoull(tmp, &sz, 16);
            iss >> comment;// #
            iss >> comment;// comment
            curr_map[offset] = mask;
        }

        EXPECT_NE(0ull, curr_map.size()) << "Expected at least one register in allowlist.";

        bool user_msr_is_loaded = false;
        for (auto it = curr_map.begin(); it != curr_map.end(); ++it) {
            offset = it->first;
            if (offset == user_added_offset) {
                user_msr_is_loaded = true;
            }
            mask = it->second;
            auto leg_it = legacy_map.find(offset);
            if (leg_it == legacy_map.end()) {
                //not found error
                if (!mask && offset != user_added_offset) {
                    FAIL() << std::setfill('0') << std::hex << "new read offset 0x"
                           << std::setw(8) << offset << " introduced";
                }
                continue;
            }
            uint64_t leg_mask = leg_it->second;
            EXPECT_EQ(mask, mask & leg_mask) << std::setfill('0') << std::hex
                                             << "offset 0x" << std::setw(8) << offset
                                             << "write mask change detected, from 0x"
                                             << std::setw(16) << leg_mask << " to 0x"
                                             << mask << " bitwise AND yields 0x"
                                             << (mask & leg_mask);
        }
        EXPECT_TRUE(user_msr_is_loaded);
    }
}

TEST_F(MSRIOGroupTest, parse_json_msrs_error_top_level)
{
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs("{}}"),
                               GEOPM_ERROR_INVALID,
                               "detected a malformed json string");

    const std::map<std::string, Json> complete {
        {"msrs", {}}
    };
    std::map<std::string, Json> input = complete;

    // unexpected keys
    input["extra"] = "extra";
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "unexpected key \"extra\" found at top level");


    // expected keys
    std::vector<std::string> top_level = {"msrs"};
    for (auto key : top_level) {
        input = complete;
        input.erase(key);
        GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                                   GEOPM_ERROR_INVALID,
                                   "\"" + key + "\" key is required");
    }

    // check types
    input = complete;
    input["msrs"] = "none";
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "\"msrs\" must be an object at top level");

    input = complete;
    input["msrs"] = Json::object{ {"MSR_ONE", 1} };
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "msr \"MSR_ONE\" must be an object");
}

TEST_F(MSRIOGroupTest, parse_json_msrs_error_msrs)
{
    const std::map<std::string, Json> complete {
        {"offset", "0x10"},
        {"domain", "cpu"},
        {"fields", Json::object{}}
    };
    std::map<std::string, Json> input;
    std::map<std::string, Json> msr = complete;
    msr["extra"] = "extra";
    input["msrs"] = Json::object{ {"MSR_ONE", msr} };
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "unexpected key \"extra\" found in msr \"MSR_ONE\"");

    // required keys
    std::vector<std::string> msr_keys {"offset", "domain", "fields"};
    for (auto key : msr_keys) {
        msr = complete;
        msr.erase(key);
        input["msrs"] = Json::object{ {"MSR_ONE", msr} };
        GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                                   GEOPM_ERROR_INVALID,
                                   "\"" + key + "\" key is required in msr \"MSR_ONE\"");
    }

    // check types
    msr = complete;
    msr["offset"] = 10;
    input["msrs"] = Json::object{ {"MSR_ONE", msr} };
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "\"offset\" must be a hex string and non-zero in msr \"MSR_ONE\"");
    msr = complete;
    msr["offset"] = "invalid";
    input["msrs"] = Json::object{ {"MSR_ONE", msr} };
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "\"offset\" must be a hex string and non-zero in msr \"MSR_ONE\"");
    for (std::string offset : {"0x", "0x10zz", "0x100000000", "0xFFFFFFFFFFFFFFFFFF"}) {
        msr = complete;
        msr["offset"] = offset;
        input["msrs"] = Json::object{ {"MSR_ONE", msr} };
        GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                                   GEOPM_ERROR_INVALID,
                                   "\"offset\" must be a hex string and non-zero in msr \"MSR_ONE\"");
    }
    msr = complete;
    msr["domain"] = 3;
    input["msrs"] = Json::object{ {"MSR_ONE", msr} };
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "\"domain\" must be a valid domain string in msr \"MSR_ONE\"");
    msr = complete;
    msr["domain"] = "unknown";
    input["msrs"] = Json::object{ {"MSR_ONE", msr} };
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "\"domain\" must be a valid domain string in msr \"MSR_ONE\"");
    msr = complete;
    msr["fields"] = "none";
    input["msrs"] = Json::object{ {"MSR_ONE", msr} };
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "\"fields\" must be an object in msr \"MSR_ONE\"");
    msr = complete;
    msr["fields"] = Json::object{ {"FIELD_RO", 2} };
    input["msrs"] = Json::object{ {"MSR_ONE", msr} };
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "\"FIELD_RO\" field within msr \"MSR_ONE\" must be an object");
}

TEST_F(MSRIOGroupTest, parse_json_msrs_error_fields)
{
    const std::map<std::string, Json> header {
        {"offset", "0x10"},
        {"domain", "cpu"},
    };
    const std::map<std::string, Json> complete {
        {"begin_bit", 1},
        {"end_bit", 4},
        {"function", "scale"},
        {"units", "hertz"},
        {"scalar", 2},
        {"writeable", false},
        {"behavior", "variable"},
        {"aggregation", "average"}
    };
    std::map<std::string, Json> fields, msr, input;
    // used to rebuild the Json object with the "fields" section updated
    auto reset_input = [header, complete, &fields, &msr, &input]() {
        msr = header;
        msr["fields"] = Json::object{ {"FIELD_RO", fields} };
        input["msrs"] = Json::object{ {"MSR_ONE", msr} };
    };

    fields = complete;
    fields["extra"] = "extra";
    reset_input();
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "unexpected key \"extra\" found in \"MSR_ONE:FIELD_RO\"");

    // required keys
    std::vector<std::string> field_keys {"begin_bit", "end_bit", "function",
                                         "units", "scalar", "writeable", "behavior", "aggregation"
    };
    for (auto key : field_keys) {
        fields = complete;
        fields.erase(key);
        reset_input();
        GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                                   GEOPM_ERROR_INVALID,
                                   "\"" + key + "\" key is required in \"MSR_ONE:FIELD_RO\"");
    }

    // check types
    fields = complete;
    fields["begin_bit"] = "one";
    reset_input();
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "\"begin_bit\" must be an integer in \"MSR_ONE:FIELD_RO\"");
    fields = complete;
    fields["begin_bit"] = 1.1;
    reset_input();
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "\"begin_bit\" must be an integer in \"MSR_ONE:FIELD_RO\"");
    fields = complete;
    fields["end_bit"] = "four";
    reset_input();
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "\"end_bit\" must be an integer in \"MSR_ONE:FIELD_RO\"");
    fields = complete;
    fields["end_bit"] = 4.4;
    reset_input();
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "\"end_bit\" must be an integer in \"MSR_ONE:FIELD_RO\"");
    fields = complete;
    fields["end_bit"] = 1e10;
    reset_input();
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "\"end_bit\" must be an integer in \"MSR_ONE:FIELD_RO\"");
    const std::vector<std::pair<int, int> > bad_bits {{-1, 4}, {4, 1}, {1, 64}, {0, 63}};
    for (const auto &bits : bad_bits) {
        fields = complete;
        fields["begin_bit"] = bits.first;
        fields["end_bit"] = bits.second;
        reset_input();
        GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                                   GEOPM_ERROR_INVALID,
                                   "must select fewer than 64 bits with 0 <= begin_bit <= end_bit <= 63 in \"MSR_ONE:FIELD_RO\"");
    }
    for (double scalar : {0.0, -2.0}) {
        fields = complete;
        fields["scalar"] = scalar;
        reset_input();
        GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                                   GEOPM_ERROR_INVALID,
                                   "\"scalar\" must be a positive finite number in \"MSR_ONE:FIELD_RO\"");
    }
    fields = complete;
    fields["function"] = 2;
    reset_input();
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "\"function\" must be a valid function string in \"MSR_ONE:FIELD_RO\"");
    fields = complete;
    fields["units"] = 3;
    reset_input();
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "\"units\" must be a string in \"MSR_ONE:FIELD_RO\"");
    fields = complete;
    fields["scalar"] = "two";
    reset_input();
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "\"scalar\" must be a number in \"MSR_ONE:FIELD_RO\"");
    fields = complete;
    fields["writeable"] = 0;
    reset_input();
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "\"writeable\" must be a bool in \"MSR_ONE:FIELD_RO\"");
    fields = complete;
    fields["aggregation"] = "invalid";
    reset_input();
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "\"aggregation\" must be a valid aggregation function name in \"MSR_ONE:FIELD_RO\"");
    fields = complete;
    fields["description"] = 1.0;
    reset_input();
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "\"description\" must be a string in \"MSR_ONE:FIELD_RO\"");

    fields = complete;
    fields["behavior"] = 1.0;
    reset_input();
    GEOPM_EXPECT_THROW_MESSAGE(m_msrio_group->parse_json_msrs(Json(input).dump()),
                               GEOPM_ERROR_INVALID,
                               "\"behavior\" must be a valid behavior string in \"MSR_ONE:FIELD_RO\"");
}

TEST_F(MSRIOGroupTest, parse_json_msrs)
{
    std::string json = R"({ "msrs": {
           "MSR_ONE": { "offset": "0x12", "domain": "package",
               "fields": {
                   "FIELD_RO" : {
                       "begin_bit": 1,
                       "end_bit": 4,
                       "function": "scale",
                       "units": "hertz",
                       "scalar": 2,
                       "behavior": "variable",
                       "writeable": false,
                       "aggregation": "average",
                       "description": "a beautiful and clear description of a field"
                   }
               }
           },
           "MSR_TWO": { "offset": "0x10", "domain": "cpu",
               "fields": {
                   "FIELD_RW" : {
                       "begin_bit": 1,
                       "end_bit": 4,
                       "function": "scale",
                       "units": "hertz",
                       "scalar": 2,
                       "behavior": "label",
                       "writeable": true,
                       "aggregation": "expect_same"
                   }
               }
           }
    } } )";
    m_msrio_group->parse_json_msrs(json);
    auto signals = m_msrio_group->signal_names();
    std::set<std::string> expected_signals = {"MSR::MSR_ONE:FIELD_RO", "MSR::MSR_TWO:FIELD_RW"};
    for (const auto &name : expected_signals) {
        EXPECT_TRUE(signals.find(name) != signals.end()) << "Expected signal " << name << " not found in IOGroup.";
    }
    auto controls = m_msrio_group->control_names();
    std::set<std::string> expected_controls = {"MSR::MSR_TWO:FIELD_RW"};
    for (const auto &name : expected_controls) {
        EXPECT_TRUE(controls.find(name) != controls.end()) << "Expected control " << name << " not found in IOGroup.";
    }
    EXPECT_TRUE(is_agg_average(m_msrio_group->agg_function("MSR::MSR_ONE:FIELD_RO")));
    EXPECT_EQ("    description: a beautiful and clear description of a field\n"
              "    units: hertz\n"
              "    aggregation: average\n"
              "    domain: package\n"
              "    iogroup: MSRIOGroup",
              m_msrio_group->signal_description("MSR::MSR_ONE:FIELD_RO"));
    EXPECT_TRUE(is_agg_expect_same(m_msrio_group->agg_function("MSR::MSR_TWO:FIELD_RW")));
}

TEST_F(MSRIOGroupTest, batch_calls_no_push)
{
    // Make sure calling read_batch and write batch with nothing
    // pushed does not call into ioctl.
    EXPECT_CALL(*m_msrio, read_batch()).Times(0);
    EXPECT_CALL(*m_msrio, write_batch()).Times(0);
    m_msrio_group->read_batch();
    m_msrio_group->write_batch();
}

TEST_F(MSRIOGroupTest, save_restore_control)
{
    // Verify that all controls can be read as signals
    auto control_set = m_msrio_group->control_names();
    auto signal_set = m_msrio_group->signal_names();
    std::vector<std::string> difference(control_set.size());

    auto it = std::set_difference(control_set.cbegin(), control_set.cend(),
                                  signal_set.cbegin(), signal_set.cend(),
                                  difference.begin());
    difference.resize(it - difference.begin());

    std::string err_msg = "The following controls are not readable as signals: \n";
    for (auto &sig : difference) {
        err_msg += "    " + sig + '\n';
    }
    EXPECT_EQ((unsigned int) 0, difference.size()) << err_msg;

    std::string file_name = "tmp_file";
    EXPECT_CALL(*m_mock_save_ctl, write_json(file_name));
    m_msrio_group->save_control(file_name);
    EXPECT_CALL(*m_mock_save_ctl, restore(_));
    m_msrio_group->restore_control(file_name);
}

TEST_F(MSRIOGroupTest, turbo_ratio_limit_writability)
{
    static const uint64_t platform_info_offset = 0xce;
    static const uint64_t trl_writable_bit_in_platform_info = 28;
    std::shared_ptr<MockCpuid> cpuid_ptr = std::make_shared<MockCpuid>();
    EXPECT_CALL(*cpuid_ptr, cpuid()).WillRepeatedly(Return(MSRIOGroup::M_CPUID_ICX));

    { // All domains are writable. Expect that there is a control
        EXPECT_CALL(*m_msrio, read_msr(_, platform_info_offset))
            .Times(m_num_package)
            .WillRepeatedly(Return(1 << trl_writable_bit_in_platform_info));

        m_msrio_group = geopm::make_unique<MSRIOGroup>(
            *m_topo, m_msrio, cpuid_ptr, m_mock_save_ctl);
        for (int i = 0; i < 7; ++i) {
            std::ostringstream signal_name_oss;
            signal_name_oss << "MSR::TURBO_RATIO_LIMIT:MAX_RATIO_LIMIT_" << i;
            EXPECT_TRUE(m_msrio_group->is_valid_signal(signal_name_oss.str()))
                << "Expected signal for " << signal_name_oss.str();
            EXPECT_TRUE(m_msrio_group->is_valid_control(signal_name_oss.str()))
                << "Expected control for " << signal_name_oss.str();
        }
    }

    { // No domains are writable. Expect that there is not a control
        EXPECT_CALL(*m_msrio, read_msr(_, platform_info_offset))
            .Times(m_num_package)
            .WillRepeatedly(Return(0 << trl_writable_bit_in_platform_info));

        m_msrio_group = geopm::make_unique<MSRIOGroup>(
            *m_topo, m_msrio, cpuid_ptr, m_mock_save_ctl);
        for (int i = 0; i < 7; ++i) {
            std::ostringstream signal_name_oss;
            signal_name_oss << "MSR::TURBO_RATIO_LIMIT:MAX_RATIO_LIMIT_" << i;
            EXPECT_TRUE(m_msrio_group->is_valid_signal(signal_name_oss.str()))
                << "Expected signal for " << signal_name_oss.str();
            EXPECT_FALSE(m_msrio_group->is_valid_control(signal_name_oss.str()))
                << "Expected no control for " << signal_name_oss.str();
        }
    }

    { // Some domains are writable. Expect that there is not a control
        EXPECT_CALL(*m_msrio, read_msr(_, platform_info_offset))
            .WillOnce(Return(1 << trl_writable_bit_in_platform_info))
            .WillRepeatedly(Return(0 << trl_writable_bit_in_platform_info));

        m_msrio_group = geopm::make_unique<MSRIOGroup>(
            *m_topo, m_msrio, cpuid_ptr, m_mock_save_ctl);
        for (int i = 0; i < 7; ++i) {
            std::ostringstream signal_name_oss;
            signal_name_oss << "MSR::TURBO_RATIO_LIMIT:MAX_RATIO_LIMIT_" << i;
            EXPECT_TRUE(m_msrio_group->is_valid_signal(signal_name_oss.str()))
                << "Expected signal for " << signal_name_oss.str();
            EXPECT_FALSE(m_msrio_group->is_valid_control(signal_name_oss.str()))
                << "Expected no control for " << signal_name_oss.str();
        }
    }
}

TEST_F(MSRIOGroupTest, power_limit_enable_bit)
{
    const uint64_t platform_power_limit_offset = 0x65C;
    const int pl1_limit_enable_bit = 17;
    const uint64_t pl1_limit_enable_mask = 1ULL << pl1_limit_enable_bit;
    const int PL1_LIMIT_0 = 102;

    // When BOARD_POWER_LIMIT_CONTROL is pushed, it should also push the enable limit control
    // Expect 2 add_write calls per CPU: one for BOARD_POWER_LIMIT_CONTROL and one for MSR::PLATFORM_POWER_LIMIT:PL1_LIMIT_ENABLE
    for (int ii = 0; ii < m_num_cpu; ++ii){
        EXPECT_CALL(*m_msrio, add_write(ii, platform_power_limit_offset)).Times(2)
            .WillRepeatedly(Return(PL1_LIMIT_0));
    }

    // Push BOARD_POWER_LIMIT_CONTROL
    int power_limit_idx = m_msrio_group->push_control("BOARD_POWER_LIMIT_CONTROL", GEOPM_DOMAIN_BOARD, 0);

    // Test case 1: Setting power limit to a non-zero value
    // Expect that the power limit is set to the provided value and the enable bit is set to 1
    const uint64_t encoded_power_200w = 0x640ULL;  // 200W in 1/8W units
    // Set limit enable bit to 1
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_0, pl1_limit_enable_mask, pl1_limit_enable_mask)).Times(m_num_cpu);
    // Set power limit to 200
    // The PL1_POWER_LIMIT field is 16:0, which is 1 less than the PL1_LIMIT_ENABLE
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_0, encoded_power_200w, pl1_limit_enable_mask - 1)).Times(m_num_cpu);

    m_msrio_group->adjust(power_limit_idx, 200);

    // Test case 2: Setting power limit to 0
    // Expect that the power limit is set to 0 and the enable bit is also set to 0
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_0, 0, pl1_limit_enable_mask)).Times(m_num_cpu);
    // Set power limit to 0
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_0, 0, pl1_limit_enable_mask - 1)).Times(m_num_cpu);

    m_msrio_group->adjust(power_limit_idx, 0);

    // Test case 3: Setting power limit back to a non-zero value
    // Expect that the enable bit is set back to 1
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_0, pl1_limit_enable_mask, pl1_limit_enable_mask)).Times(m_num_cpu);
    // Set power limit to 200
    EXPECT_CALL(*m_msrio, adjust(PL1_LIMIT_0, encoded_power_200w, pl1_limit_enable_mask - 1)).Times(m_num_cpu);

    m_msrio_group->adjust(power_limit_idx, 200);
}

TEST_F(MSRIOGroupTest, allowlist_c_api_bounds)
{
    char buf[8] = {};
    EXPECT_EQ(GEOPM_ERROR_INVALID, geopm_msr_allowlist(0, buf));
    EXPECT_EQ(GEOPM_ERROR_INVALID, geopm_msr_allowlist(sizeof(buf), nullptr));
}
