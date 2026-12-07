/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef ALIGNEDBUFFER_HPP_INCLUDE
#define ALIGNEDBUFFER_HPP_INCLUDE

#include <cerrno>
#include <cstddef>
#include <limits>
#include <memory>
#include <new>
#include <string>

#include "geopm/Exception.hpp"

namespace geopm
{
    struct AlignedDeleter
    {
        size_t align = 0;
        void operator()(void *ptr) const noexcept
        {
            ::operator delete(ptr, std::align_val_t(align));
        }
    };

    template <typename T>
    using AlignedBuffer = std::unique_ptr<T[], AlignedDeleter>;

    template <typename T>
    AlignedBuffer<T> make_aligned_buffer(size_t count, size_t align, const std::string &caller)
    {
        if (count > std::numeric_limits<size_t>::max() / sizeof(T)) {
            throw Exception(caller + ": aligned allocation size overflow",
                            ENOMEM, __FILE__, __LINE__);
        }
        void *const raw = ::operator new(count * sizeof(T), std::align_val_t(align), std::nothrow);
        if (raw == nullptr) {
            throw Exception(caller + ": aligned allocation failed",
                            ENOMEM, __FILE__, __LINE__);
        }
        return AlignedBuffer<T>(static_cast<T *>(raw), AlignedDeleter{align});
    }
}

#endif
