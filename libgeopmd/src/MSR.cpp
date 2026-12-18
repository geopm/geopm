/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */


#include "MSR.hpp"
#include "geopm/Exception.hpp"

namespace geopm
{
    const std::map<std::string, MSR::m_function_e> MSR::M_FUNCTION_STRING = {
        {"scale", M_FUNCTION_SCALE},
        {"log_half", M_FUNCTION_LOG_HALF},
        {"7_bit_float", M_FUNCTION_7_BIT_FLOAT},
        {"overflow", M_FUNCTION_OVERFLOW},
        {"logic", M_FUNCTION_LOGIC},
    };

    MSR::m_function_e MSR::string_to_function(const std::string &str)
    {
        auto it = M_FUNCTION_STRING.find(str);
        if (it == M_FUNCTION_STRING.end()) {
            throw Exception("MSR::string_to_function(): invalid function string",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        return it->second;
    }

    uint64_t MSR::field_mask(int begin_bit, int end_bit)
    {
        if (begin_bit > end_bit) {
            throw Exception("MSR::field_mask(): begin bit must be <= end bit",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        if (begin_bit < 0 || end_bit > 63) {
            throw Exception("MSR::field_mask(): bits must be in the range [0, 63]",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        const int num_bit = end_bit - begin_bit + 1;
        if (num_bit == 64) {
            throw Exception("MSR::field_mask(): 64-bit fields are not supported",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        return ((1ULL << num_bit) - 1) << begin_bit;
    }
}
