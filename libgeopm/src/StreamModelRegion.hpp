/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef STREAMMODELREGION_HPP_INCLUDE
#define STREAMMODELREGION_HPP_INCLUDE

#include "AlignedBuffer.hpp"
#include "geopm/ModelRegion.hpp"

namespace geopm
{
    class StreamModelRegion : public ModelRegion
    {
        public:
            StreamModelRegion(double big_o_in,
                              int verbosity,
                              bool do_imbalance,
                              bool do_progress,
                              bool do_unmarked);
            StreamModelRegion(const StreamModelRegion &other) = delete;
            StreamModelRegion &operator=(const StreamModelRegion &other) = delete;
            virtual ~StreamModelRegion();
            void big_o(double big_o) override;
            void run(void) override;
            void num_progress_updates(double big_o_in) override;
        protected:
            AlignedBuffer<double> m_array_a;
            AlignedBuffer<double> m_array_b;
            AlignedBuffer<double> m_array_c;
            size_t m_array_len;
            const size_t m_align;
        private:
            void cleanup(void);
    };
}

#endif
