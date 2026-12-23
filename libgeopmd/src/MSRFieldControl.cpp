/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */


#include <iostream>
#include <sstream>

#include "MSRFieldControl.hpp"
#include "MSRIO.hpp"
#include "MSR.hpp"
#include "geopm/Exception.hpp"
#include "geopm_debug.hpp"

namespace geopm
{
    static double inverse_scalar(double scalar)
    {
        if (!(scalar > 0.0) || !std::isfinite(scalar) ||
            !std::isfinite(1.0 / scalar)) {
            throw Exception("MSRFieldControl: scalar must be a positive finite number",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        return 1.0 / scalar;
    }

    MSRFieldControl::MSRFieldControl(std::shared_ptr<MSRIO> msrio,
                                     int cpu,
                                     uint64_t offset,
                                     int begin_bit,
                                     int end_bit,
                                     int function,
                                     double scalar)
        : m_msrio(std::move(msrio))
        , m_save_restore_ctx(-1)
        , m_cpu(cpu)
        , m_offset(offset)
        , m_mask(MSR::field_mask(begin_bit, end_bit))
        , m_shift(begin_bit)
        , m_num_bit(end_bit - begin_bit + 1)
        , m_function(function)
        , m_inverse(inverse_scalar(scalar))
        , m_is_batch_ready(false)
        , m_adjust_idx(-1)
        , m_save_idx(-1)
        , m_restore_idx(-1)
        , m_saved_msr_value(0)
    {
        if (m_msrio == nullptr) {
            throw Exception("MSRFieldControl: cannot construct with null MSRIO",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        if (m_function < 0 || m_function >= MSR::M_NUM_FUNCTION ||
            m_function == MSR::M_FUNCTION_OVERFLOW) {
            throw Exception("MSRFieldControl: unsupported encode function.",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        const uint64_t offset_mask = m_msrio->system_write_mask(m_offset);
        if ((m_mask & offset_mask) != m_mask) {
            std::ostringstream except;
            except << "MSRFieldControl: Offset 0x" << std::hex << m_offset << " has an incompatible write "
                   << "mask.  Bit field expected: 0x" << m_mask << " Whole MSR actual: 0x" << offset_mask;
            throw Exception(except.str(), GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
    }

    void MSRFieldControl::setup_batch(void)
    {
        GEOPM_DEBUG_ASSERT(m_msrio != nullptr, "null MSRIO");
        if (!m_is_batch_ready) {
            m_adjust_idx = m_msrio->add_write(m_cpu, m_offset);
            m_is_batch_ready = true;
        }
    }

    uint64_t MSRFieldControl::encode(double value) const
    {
        if (!std::isfinite(value)) {
            throw Exception("MSRFieldControl::encode(): value must be finite",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        double field_value = 0.0;
        double scaled_value = 0.0;
        int float_exp = 0;
        double float_mant = 0.0;
        uint64_t float_y = 0, float_z = 0;
        switch (m_function) {
            case MSR::M_FUNCTION_SCALE:
                field_value = m_inverse * value;
                break;
            case MSR::M_FUNCTION_LOG_HALF:
                // F = S * 2.0 ^ -X =>
                // X = log2(S / F)
                if (value <= 0) {
                    throw Exception("MSRFieldControl::encode(): input value <= 0 for M_FUNCTION_LOG_HALF",
                                    GEOPM_ERROR_INVALID, __FILE__, __LINE__);
                }
                field_value = -1.0 * std::log2(m_inverse * value);
                break;
            case MSR::M_FUNCTION_7_BIT_FLOAT:
                // F = S * 2 ^ Y * (1.0 + Z / 4.0)
                // Y in bits [0:5) and Z in bits [5:7)
                if (value <= 0) {
                    throw Exception("MSRFieldControl::encode(): input value <= 0 for M_FUNCTION_7_BIT_FLOAT",
                                    GEOPM_ERROR_INVALID, __FILE__, __LINE__);
                }
                scaled_value = m_inverse * value;
                // scaled_value = float_mant * 2 ^ float_exp with float_mant in [0.5, 1)
                float_mant = std::frexp(scaled_value, &float_exp);
                if (!std::isfinite(scaled_value) || float_exp < 1 || float_exp > 32) {
                    throw Exception("MSRFieldControl::encode(): value out of range for M_FUNCTION_7_BIT_FLOAT",
                                    GEOPM_ERROR_INVALID, __FILE__, __LINE__);
                }
                float_y = float_exp - 1;
                float_z = (uint64_t)(4.0 * (2.0 * float_mant - 1.0));
                field_value = static_cast<double>(float_y | (float_z << 5));
                break;
            case MSR::M_FUNCTION_LOGIC:
                field_value = (value != 0.0);
                break;
            default:
                GEOPM_DEBUG_ASSERT(false, "unsupported encode function");
                break;
        }
        // Conversion to an integer truncates toward zero
        if (!(field_value > -1.0 && field_value < std::ldexp(1.0, m_num_bit))) {
            std::ostringstream except;
            except << "MSRFieldControl::encode(): value " << value
                   << " is out of range for the field with " << m_num_bit << " bits";
            throw Exception(except.str(), GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        return ((uint64_t)field_value << m_shift) & m_mask;
    }

    void MSRFieldControl::adjust(double value)
    {
        GEOPM_DEBUG_ASSERT(m_msrio != nullptr, "null MSRIO");
        if (!m_is_batch_ready) {
            throw Exception("MSRFieldControl::adjust(): cannot call adjust() before setup_batch()",
                            GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        m_msrio->adjust(m_adjust_idx, encode(value), m_mask);
    }

    void MSRFieldControl::write(double value)
    {
        GEOPM_DEBUG_ASSERT(m_msrio != nullptr, "null MSRIO");
        m_msrio->write_msr(m_cpu, m_offset, encode(value), m_mask);
    }

    void MSRFieldControl::save(void)
    {
        GEOPM_DEBUG_ASSERT(m_msrio != nullptr, "null MSRIO");
        m_saved_msr_value = m_msrio->sample(m_save_idx, m_save_restore_ctx);
        m_saved_msr_value &= m_mask;
    }

    void MSRFieldControl::restore(void)
    {
        GEOPM_DEBUG_ASSERT(m_msrio != nullptr, "null MSRIO");
        m_msrio->adjust(m_restore_idx, m_saved_msr_value, m_mask, m_save_restore_ctx);
    }

    void MSRFieldControl::add_save_restore_context(int ctx)
    {
        GEOPM_DEBUG_ASSERT(m_msrio != nullptr, "null MSRIO");
        m_save_restore_ctx = ctx;
        m_save_idx = m_msrio->add_read(m_cpu, m_offset, m_save_restore_ctx);
        m_restore_idx = m_msrio->add_write(m_cpu, m_offset, m_save_restore_ctx);
    }
}
