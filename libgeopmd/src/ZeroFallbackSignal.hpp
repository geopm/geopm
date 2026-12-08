/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef ZEROFALLBACKSIGNAL_HPP_INCLUDE
#define ZEROFALLBACKSIGNAL_HPP_INCLUDE

#include <memory>

#include "Signal.hpp"

namespace geopm
{
    /// A composite signal used by an IOGroup to report a primary signal,
    /// except when the primary signal reads zero.  A zero means the
    /// platform did not report a value, so the signal reports a fraction
    /// of a reference signal instead.  The reference is only read when
    /// the primary reads zero.  If the reference is not positive, the
    /// zero is reported unchanged.
    class ZeroFallbackSignal : public Signal
    {
        public:
            ZeroFallbackSignal(std::shared_ptr<Signal> primary,
                               std::shared_ptr<Signal> reference,
                               double reference_fraction);
            ZeroFallbackSignal(const ZeroFallbackSignal &other) = delete;
            ZeroFallbackSignal &operator=(const ZeroFallbackSignal &other) = delete;
            virtual ~ZeroFallbackSignal() = default;
            void setup_batch(void) override;
            double sample(void) override;
            double read(void) const override;
        private:
            std::shared_ptr<Signal> m_primary;
            std::shared_ptr<Signal> m_reference;
            double m_reference_fraction;
            bool m_is_batch_ready;
    };
}

#endif
