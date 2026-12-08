/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */


#include <cmath>
#include <memory>
#include <vector>

#include "gtest/gtest.h"
#include "gmock/gmock.h"

#include "ZeroFallbackSignal.hpp"
#include "geopm/Helper.hpp"
#include "geopm_test.hpp"
#include "MockSignal.hpp"

using geopm::ZeroFallbackSignal;
using testing::Return;

class ZeroFallbackSignalTest : public ::testing::Test
{
    protected:
        void SetUp();
        std::shared_ptr<MockSignal> m_primary;
        std::shared_ptr<MockSignal> m_reference;
        std::shared_ptr<ZeroFallbackSignal> m_sig;
};

void ZeroFallbackSignalTest::SetUp()
{
    m_primary = std::make_shared<MockSignal>();
    m_reference = std::make_shared<MockSignal>();
    m_sig = std::make_shared<ZeroFallbackSignal>(m_primary, m_reference, 0.5);
}

TEST_F(ZeroFallbackSignalTest, read_nonzero_primary)
{
    // The reference is not read when the primary has a value.
    EXPECT_CALL(*m_primary, read()).WillOnce(Return(125.5));
    EXPECT_CALL(*m_reference, read()).Times(0);
    EXPECT_DOUBLE_EQ(125.5, m_sig->read());
}

TEST_F(ZeroFallbackSignalTest, read_zero_primary)
{
    EXPECT_CALL(*m_primary, read()).WillOnce(Return(0.0));
    EXPECT_CALL(*m_reference, read()).WillOnce(Return(500.0));
    EXPECT_DOUBLE_EQ(250.0, m_sig->read());
}

TEST_F(ZeroFallbackSignalTest, read_zero_primary_without_reference)
{
    // A reference that is zero, negative, or NaN leaves the zero in place.
    for (double reference : std::vector<double>{0.0, -10.0, NAN}) {
        EXPECT_CALL(*m_primary, read()).WillOnce(Return(0.0));
        EXPECT_CALL(*m_reference, read()).WillOnce(Return(reference));
        EXPECT_EQ(0.0, m_sig->read()) << "reference " << reference;
    }
}

TEST_F(ZeroFallbackSignalTest, read_nan_primary)
{
    // A primary that has no value yet is passed through, not replaced.
    EXPECT_CALL(*m_primary, read()).WillOnce(Return(NAN));
    EXPECT_CALL(*m_reference, read()).Times(0);
    EXPECT_TRUE(std::isnan(m_sig->read()));
}

TEST_F(ZeroFallbackSignalTest, sample_nonzero_primary)
{
    EXPECT_CALL(*m_primary, setup_batch());
    EXPECT_CALL(*m_reference, setup_batch());
    m_sig->setup_batch();

    EXPECT_CALL(*m_primary, sample()).WillOnce(Return(125.5));
    EXPECT_CALL(*m_reference, sample()).Times(0);
    EXPECT_DOUBLE_EQ(125.5, m_sig->sample());
}

TEST_F(ZeroFallbackSignalTest, sample_zero_primary)
{
    EXPECT_CALL(*m_primary, setup_batch());
    EXPECT_CALL(*m_reference, setup_batch());
    m_sig->setup_batch();

    EXPECT_CALL(*m_primary, sample()).WillOnce(Return(0.0));
    EXPECT_CALL(*m_reference, sample()).WillOnce(Return(500.0));
    EXPECT_DOUBLE_EQ(250.0, m_sig->sample());

    // The fallback follows later batches.
    EXPECT_CALL(*m_primary, sample()).WillOnce(Return(0.0));
    EXPECT_CALL(*m_reference, sample()).WillOnce(Return(300.0));
    EXPECT_DOUBLE_EQ(150.0, m_sig->sample());
}

TEST_F(ZeroFallbackSignalTest, sample_zero_primary_without_reference)
{
    EXPECT_CALL(*m_primary, setup_batch());
    EXPECT_CALL(*m_reference, setup_batch());
    m_sig->setup_batch();

    EXPECT_CALL(*m_primary, sample()).WillOnce(Return(0.0));
    EXPECT_CALL(*m_reference, sample()).WillOnce(Return(0.0));
    EXPECT_EQ(0.0, m_sig->sample());
}

TEST_F(ZeroFallbackSignalTest, setup_batch)
{
    // setup batch can be called multiple times without further side effects
    EXPECT_CALL(*m_primary, setup_batch()).Times(1);
    EXPECT_CALL(*m_reference, setup_batch()).Times(1);
    m_sig->setup_batch();
    m_sig->setup_batch();
}

TEST_F(ZeroFallbackSignalTest, errors)
{
#ifdef GEOPM_DEBUG
    // cannot construct with null signals
    GEOPM_EXPECT_THROW_MESSAGE(ZeroFallbackSignal(nullptr, m_reference, 0.5),
                               GEOPM_ERROR_LOGIC,
                               "primary and reference cannot be null");
    GEOPM_EXPECT_THROW_MESSAGE(ZeroFallbackSignal(m_primary, nullptr, 0.5),
                               GEOPM_ERROR_LOGIC,
                               "primary and reference cannot be null");
    // cannot construct with a fraction that is not positive
    GEOPM_EXPECT_THROW_MESSAGE(ZeroFallbackSignal(m_primary, m_reference, 0.0),
                               GEOPM_ERROR_LOGIC,
                               "fraction must be positive");
    GEOPM_EXPECT_THROW_MESSAGE(ZeroFallbackSignal(m_primary, m_reference, -0.5),
                               GEOPM_ERROR_LOGIC,
                               "fraction must be positive");
#endif

    // cannot call sample without batch setup
    GEOPM_EXPECT_THROW_MESSAGE(m_sig->sample(), GEOPM_ERROR_RUNTIME,
                               "setup_batch() must be called before sample()");
}
