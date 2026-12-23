/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */


#include <cmath>
#include <memory>
#include <vector>

#include "gtest/gtest.h"
#include "gmock/gmock.h"

#include "MSRFieldControl.hpp"
#include "MSR.hpp"
#include "geopm/Helper.hpp"
#include "MockMSRIO.hpp"
#include "geopm_test.hpp"

using geopm::MSRFieldControl;
using geopm::MSR;
using testing::Return;
using testing::_;

class MSRFieldControlTest : public ::testing::Test
{
    protected:
        void SetUp();
        void set_up_default_expectations();

        std::shared_ptr<MockMSRIO> m_msrio;
        int m_cpu;
        int m_save_restore_ctx;
        int m_save_idx;
        int m_restore_idx;
        uint64_t m_offset;
        int m_begin_bit;
        int m_end_bit;
        uint64_t m_mask;
        int m_idx;
};

void MSRFieldControlTest::SetUp()
{
    m_msrio = std::make_shared<MockMSRIO>();
    m_cpu = 1;
    m_save_restore_ctx = 1;
    m_save_idx = 1;
    m_restore_idx = 1;
    m_offset = 0xABC;
    m_begin_bit = 16;
    m_end_bit = 23;
    m_mask = 0xFF0000;
    m_idx = 42;
}

void MSRFieldControlTest::set_up_default_expectations()
{
    EXPECT_CALL(*m_msrio, system_write_mask(m_offset))
        .WillOnce(Return(~0ULL));
}

TEST_F(MSRFieldControlTest, write_scale)
{
    double scalar = 1.5;
    set_up_default_expectations();
    auto ctl = geopm::make_unique<MSRFieldControl>(m_msrio, m_cpu, m_offset,
                                                   m_begin_bit, m_end_bit,
                                                   MSR::M_FUNCTION_SCALE, scalar);
    double value = 150;
    EXPECT_CALL(*m_msrio, write_msr(m_cpu, m_offset, 0x640000, m_mask));
    ctl->write(value);
}

TEST_F(MSRFieldControlTest, write_batch_scale)
{
    set_up_default_expectations();
    double scalar = 1.5;
    auto ctl = geopm::make_unique<MSRFieldControl>(m_msrio, m_cpu, m_offset,
                                                   m_begin_bit, m_end_bit,
                                                   MSR::M_FUNCTION_SCALE, scalar);
    double value = 150;
    EXPECT_CALL(*m_msrio, add_write(m_cpu, m_offset))
        .WillOnce(Return(m_idx));
    ctl->setup_batch();
    EXPECT_CALL(*m_msrio, adjust(m_idx, 0x640000, m_mask));
    ctl->adjust(value);
}

TEST_F(MSRFieldControlTest, write_log_half)
{
    set_up_default_expectations();
    double scalar = 1.0;
    auto ctl = geopm::make_unique<MSRFieldControl>(m_msrio, m_cpu, m_offset,
                                                   m_begin_bit, m_end_bit,
                                                   MSR::M_FUNCTION_LOG_HALF,
                                                   scalar);
    double value = 0.25;
    EXPECT_CALL(*m_msrio, write_msr(m_cpu, m_offset, 0x020000, m_mask));
    ctl->write(value);
}

TEST_F(MSRFieldControlTest, write_batch_log_half)
{
    set_up_default_expectations();
    double scalar = 1.0;
    auto ctl = geopm::make_unique<MSRFieldControl>(m_msrio, m_cpu, m_offset,
                                                   m_begin_bit, m_end_bit,
                                                   MSR::M_FUNCTION_LOG_HALF,
                                                   scalar);
    double value = 0.25;
    EXPECT_CALL(*m_msrio, add_write(m_cpu, m_offset))
        .WillOnce(Return(m_idx));
    ctl->setup_batch();
    EXPECT_CALL(*m_msrio, adjust(m_idx, 0x020000, m_mask));
    ctl->adjust(value);
}

TEST_F(MSRFieldControlTest, write_7_bit_float)
{
    set_up_default_expectations();
    double scalar = 3.0;
    auto ctl = geopm::make_unique<MSRFieldControl>(m_msrio, m_cpu, m_offset,
                                                   m_begin_bit, m_end_bit,
                                                   MSR::M_FUNCTION_7_BIT_FLOAT,
                                                   scalar);
    double value = 9.0;
    EXPECT_CALL(*m_msrio, write_msr(m_cpu, m_offset, 0x410000, m_mask));
    ctl->write(value);

    // value must be > 0
    GEOPM_EXPECT_THROW_MESSAGE(ctl->write(0), GEOPM_ERROR_INVALID,
                               "input value <= 0 for M_FUNCTION_7_BIT_FLOAT");
}

TEST_F(MSRFieldControlTest, write_batch_7_bit_float)
{
    set_up_default_expectations();
    double scalar = 3.0;
    auto ctl = geopm::make_unique<MSRFieldControl>(m_msrio, m_cpu, m_offset,
                                                   m_begin_bit, m_end_bit,
                                                   MSR::M_FUNCTION_7_BIT_FLOAT,
                                                   scalar);
    double value = 9.0;
    EXPECT_CALL(*m_msrio, add_write(m_cpu, m_offset))
        .WillOnce(Return(m_idx));
    ctl->setup_batch();
    EXPECT_CALL(*m_msrio, adjust(m_idx, 0x410000, m_mask));
    ctl->adjust(value);

    // value must be > 0
    GEOPM_EXPECT_THROW_MESSAGE(ctl->adjust(0), GEOPM_ERROR_INVALID,
                               "input value <= 0 for M_FUNCTION_7_BIT_FLOAT");

}

TEST_F(MSRFieldControlTest, setup_batch)
{
    set_up_default_expectations();
    auto ctl = geopm::make_unique<MSRFieldControl>(m_msrio, m_cpu, m_offset,
                                                   m_begin_bit, m_end_bit,
                                                   MSR::M_FUNCTION_SCALE, 1.0);
    // setup batch can be called multiple times without further side effects
    EXPECT_CALL(*m_msrio, add_write(_, _)).Times(1);
    ctl->setup_batch();
    ctl->setup_batch();
}

TEST_F(MSRFieldControlTest, errors)
{
    // cannot construct with null msrio
    GEOPM_EXPECT_THROW_MESSAGE(MSRFieldControl(nullptr, m_cpu, m_offset,
                                               m_begin_bit, m_end_bit,
                                               geopm::MSR::M_FUNCTION_SCALE, 1.0),
                               GEOPM_ERROR_INVALID, "null MSRIO");

    // cannot call adjust without setup batch
    set_up_default_expectations();
    auto ctl = geopm::make_unique<MSRFieldControl>(m_msrio, m_cpu, m_offset,
                                                   m_begin_bit, m_end_bit,
                                                   MSR::M_FUNCTION_SCALE, 1.0);
    GEOPM_EXPECT_THROW_MESSAGE(ctl->adjust(123), GEOPM_ERROR_RUNTIME,
                               "adjust() before setup_batch()");

    // invalid encode function
    GEOPM_EXPECT_THROW_MESSAGE(MSRFieldControl(m_msrio, m_cpu, m_offset,
                                               m_begin_bit, m_end_bit,
                                               -1, 1.0),
                               GEOPM_ERROR_INVALID, "unsupported encode function");
    GEOPM_EXPECT_THROW_MESSAGE(MSRFieldControl(m_msrio, m_cpu, m_offset,
                                               m_begin_bit, m_end_bit,
                                               MSR::M_FUNCTION_OVERFLOW, 1.0),
                               GEOPM_ERROR_INVALID, "unsupported encode function");

    // invalid number of bits
    GEOPM_EXPECT_THROW_MESSAGE(MSRFieldControl(m_msrio, m_cpu, m_offset,
                                               4, 0,
                                               MSR::M_FUNCTION_SCALE, 1.0),
                               GEOPM_ERROR_INVALID, "begin bit must be <= end bit");
    GEOPM_EXPECT_THROW_MESSAGE(MSRFieldControl(m_msrio, m_cpu, m_offset,
                                               -1, 4,
                                               MSR::M_FUNCTION_SCALE, 1.0),
                               GEOPM_ERROR_INVALID, "bits must be in the range [0, 63]");
    GEOPM_EXPECT_THROW_MESSAGE(MSRFieldControl(m_msrio, m_cpu, m_offset,
                                               60, 64,
                                               MSR::M_FUNCTION_SCALE, 1.0),
                               GEOPM_ERROR_INVALID, "bits must be in the range [0, 63]");
    GEOPM_EXPECT_THROW_MESSAGE(MSRFieldControl(m_msrio, m_cpu, m_offset,
                                               0, 63,
                                               MSR::M_FUNCTION_SCALE, 1.0),
                               GEOPM_ERROR_INVALID, "64-bit fields are not supported");

    // invalid scalar
    for (double scalar : std::vector<double>{0.0, -1.0, NAN, INFINITY, 1e-310}) {
        GEOPM_EXPECT_THROW_MESSAGE(MSRFieldControl(m_msrio, m_cpu, m_offset,
                                                   m_begin_bit, m_end_bit,
                                                   MSR::M_FUNCTION_SCALE, scalar),
                                   GEOPM_ERROR_INVALID, "scalar must be a positive finite number");
    }
}

TEST_F(MSRFieldControlTest, encode_scale_range)
{
    set_up_default_expectations();
    auto ctl = geopm::make_unique<MSRFieldControl>(m_msrio, m_cpu, m_offset,
                                                   m_begin_bit, m_end_bit,
                                                   MSR::M_FUNCTION_SCALE, 1.0);
    // Largest value for an 8-bit field, truncated toward zero
    EXPECT_CALL(*m_msrio, write_msr(m_cpu, m_offset, 0xFF0000, m_mask));
    ctl->write(255.9);
    // Values must not wrap around the field width
    for (double value : {256.0, 1e30, -1.0, -1e30}) {
        GEOPM_EXPECT_THROW_MESSAGE(ctl->write(value), GEOPM_ERROR_INVALID,
                                   "is out of range for the field with 8 bits");
    }
    for (double value : {NAN, INFINITY, -INFINITY}) {
        GEOPM_EXPECT_THROW_MESSAGE(ctl->write(value), GEOPM_ERROR_INVALID,
                                   "value must be finite");
    }
}

TEST_F(MSRFieldControlTest, encode_log_half_range)
{
    set_up_default_expectations();
    auto ctl = geopm::make_unique<MSRFieldControl>(m_msrio, m_cpu, m_offset,
                                                   m_begin_bit, m_end_bit,
                                                   MSR::M_FUNCTION_LOG_HALF, 1.0);
    EXPECT_CALL(*m_msrio, write_msr(m_cpu, m_offset, 0x000000, m_mask));
    ctl->write(1.0);
    EXPECT_CALL(*m_msrio, write_msr(m_cpu, m_offset, 0xFF0000, m_mask));
    ctl->write(std::ldexp(1.0, -255));
    for (double value : {0.0, -1.0}) {
        GEOPM_EXPECT_THROW_MESSAGE(ctl->write(value), GEOPM_ERROR_INVALID,
                                   "input value <= 0 for M_FUNCTION_LOG_HALF");
    }
    for (double value : {2.0, std::ldexp(1.0, -256), 1e-320}) {
        GEOPM_EXPECT_THROW_MESSAGE(ctl->write(value), GEOPM_ERROR_INVALID,
                                   "is out of range for the field with 8 bits");
    }
}

TEST_F(MSRFieldControlTest, encode_7_bit_float_range)
{
    set_up_default_expectations();
    auto ctl = geopm::make_unique<MSRFieldControl>(m_msrio, m_cpu, m_offset,
                                                   m_begin_bit, m_end_bit,
                                                   MSR::M_FUNCTION_7_BIT_FLOAT, 1.0);
    EXPECT_CALL(*m_msrio, write_msr(m_cpu, m_offset, 0x000000, m_mask));
    ctl->write(1.0);
    EXPECT_CALL(*m_msrio, write_msr(m_cpu, m_offset, 0x600000, m_mask));
    ctl->write(1.75);
    // Largest exponent: Y = 31
    EXPECT_CALL(*m_msrio, write_msr(m_cpu, m_offset, 0x1F0000, m_mask));
    ctl->write(std::ldexp(1.0, 31));
    EXPECT_CALL(*m_msrio, write_msr(m_cpu, m_offset, 0x7F0000, m_mask));
    ctl->write(std::ldexp(1.75, 31));
    for (double value : {0.5, 0.99, std::ldexp(1.0, 32), 1e300}) {
        GEOPM_EXPECT_THROW_MESSAGE(ctl->write(value), GEOPM_ERROR_INVALID,
                                   "value out of range for M_FUNCTION_7_BIT_FLOAT");
    }
}

TEST_F(MSRFieldControlTest, save_restore)
{
    set_up_default_expectations();

    EXPECT_CALL(*m_msrio, add_read(m_cpu, m_offset, m_save_restore_ctx))
        .WillOnce(Return(m_save_idx));
    EXPECT_CALL(*m_msrio, add_write(m_cpu, m_offset, m_save_restore_ctx))
        .WillOnce(Return(m_restore_idx));

    auto ctl = geopm::make_unique<MSRFieldControl>(m_msrio, m_cpu, m_offset,
                                                   m_begin_bit, m_end_bit,
                                                   MSR::M_FUNCTION_SCALE, 1.0);
    ctl->add_save_restore_context(m_save_restore_ctx);

    uint64_t saved_value = 0x420000;
    EXPECT_CALL(*m_msrio, sample(m_save_idx, m_save_restore_ctx))
        .WillOnce(Return(saved_value | 0x12));  // extra bits should be masked off for write
    ctl->save();
    EXPECT_CALL(*m_msrio, adjust(m_restore_idx, saved_value, m_mask, m_save_restore_ctx));
    ctl->restore();
}
