/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "geopm_hash.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <zlib.h>

#include "geopm/Helper.hpp"


static uint64_t _crc32(uint64_t begin, uint64_t key)
{
    const uint32_t key_32 = key;
    std::array<unsigned char, sizeof(key_32)> buf{};
    std::memcpy(buf.data(), &key_32, buf.size());
    return ::crc32(begin, buf.data(), buf.size());
}

static uint64_t _crc32(const char *key)
{
    uLong result = ::crc32(0, nullptr, 0);
    const size_t total_len = std::strlen(key);
    size_t offset = 0;
    std::array<unsigned char, 256> buf{};
    while (offset < total_len) {
        const size_t chunk = std::min(buf.size(), total_len - offset);
        std::memcpy(buf.data(), key + offset, chunk);
        result = ::crc32(result, buf.data(), chunk);
        offset += chunk;
    }
    return result;
}

namespace geopm
{
    uint64_t hash(const std::string &key)
    {
        return _crc32(key.c_str());
    }
}

uint64_t geopm_crc32_str(const char *key)
{
    return _crc32(key);
}


uint64_t geopm_crc32_u64(uint64_t begin, uint64_t key)
{
    static const geopm::DeprecationWarning warn(__func__, "consider crc32() defined in zlib.h provided by libz");
    return _crc32(begin, key);
}
