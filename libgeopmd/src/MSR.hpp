/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef MSR_HPP_INCLUDE
#define MSR_HPP_INCLUDE

#include <cstdint>
#include <string>
#include <map>

namespace geopm
{
    /// @brief This class encodes how to access fields within an MSR,
    /// but does not hold the state of any registers.
    class MSR
    {
        public:
            enum m_function_e {
                M_FUNCTION_SCALE,           // Only apply scalar value (applied by all functions)
                M_FUNCTION_LOG_HALF,        // 2.0 ^ -X
                M_FUNCTION_7_BIT_FLOAT,     // 2 ^ Y * (1.0 + Z / 4.0) : Y in [0:5), Z in [5:7)
                M_FUNCTION_LOGIC,           // A bit that controls logic
                M_FUNCTION_OVERFLOW,        // Counter that may overflow
                M_NUM_FUNCTION
            };

            /// @brief Convert a string to the corresponding m_function_e value
            static m_function_e string_to_function(const std::string &str);
            /// @brief Get the mask of the bits from begin_bit to end_bit
            ///        inclusive.
            /// @throw Exception if the bits are not within [0, 63], if
            ///        begin_bit > end_bit, or if the field spans all
            ///        64 bits.
            static uint64_t field_mask(int begin_bit, int end_bit);
        private:
            static const std::map<std::string, m_function_e> M_FUNCTION_STRING;
    };
}

#endif
