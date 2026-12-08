/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */


#include "ZeroFallbackSignal.hpp"

#include <utility>

#include "geopm/Exception.hpp"
#include "geopm_debug.hpp"

namespace geopm
{
    ZeroFallbackSignal::ZeroFallbackSignal(std::shared_ptr<Signal> primary,
                                           std::shared_ptr<Signal> reference,
                                           double reference_fraction)
        : m_primary(std::move(primary))
        , m_reference(std::move(reference))
        , m_reference_fraction(reference_fraction)
        , m_is_batch_ready(false)
    {
        GEOPM_DEBUG_ASSERT(m_primary && m_reference,
                           "Signal pointers for primary and reference cannot be null.");
        GEOPM_DEBUG_ASSERT(m_reference_fraction > 0.0,
                           "Reference fraction must be positive.");
    }

    void ZeroFallbackSignal::setup_batch(void)
    {
        if (!m_is_batch_ready) {
            m_primary->setup_batch();
            m_reference->setup_batch();
            m_is_batch_ready = true;
        }
    }

    double ZeroFallbackSignal::sample(void)
    {
        if (!m_is_batch_ready) {
            throw Exception("setup_batch() must be called before sample().",
                            GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        double result = m_primary->sample();
        if (result == 0.0) {
            const double reference = m_reference->sample();
            if (reference > 0.0) {
                result = m_reference_fraction * reference;
            }
        }
        return result;
    }

    double ZeroFallbackSignal::read(void) const
    {
        double result = m_primary->read();
        if (result == 0.0) {
            const double reference = m_reference->read();
            if (reference > 0.0) {
                result = m_reference_fraction * reference;
            }
        }
        return result;
    }
}
