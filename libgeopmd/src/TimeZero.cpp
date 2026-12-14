/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */


#include <string>

#include "geopm_time.h"
#include "geopm/Exception.hpp"


namespace geopm
{
    class TimeZero
    {
        public:
            TimeZero();
            virtual ~TimeZero() = default;
            static TimeZero &time_zero(void);
            [[nodiscard]] struct geopm_time_s time(void) const;
            [[nodiscard]] int error(void) const;
            void reset(const geopm_time_s &zero);
        private:
            struct geopm_time_s m_time_zero;
            int m_err;
    };

    TimeZero::TimeZero()
    {
        m_err = geopm_time(&m_time_zero);
    }

    TimeZero &TimeZero::time_zero(void)
    {
        static geopm::TimeZero instance;
        return instance;
    }

    struct geopm_time_s TimeZero::time(void) const
    {
        return m_time_zero;
    }

    int TimeZero::error(void) const
    {
        return m_err;
    }

    void TimeZero::reset(const geopm_time_s &zero)
    {
        m_time_zero = zero;
        m_err = 0;
    }

    struct geopm_time_s time_zero(void)
    {
        if (TimeZero::time_zero().error()) {
            throw Exception("geopm::time_zero() call to get time failed",
                            GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        return TimeZero::time_zero().time();
    }

    void time_zero_reset(const geopm_time_s &zero)
    {
        TimeZero::time_zero().reset(zero);
    }

    struct geopm_time_s time_curr(void)
    {
        struct geopm_time_s result;
        geopm_time(&result);
        return result;
    }

    struct geopm_time_s time_curr_real(void)
    {
        struct geopm_time_s result;
        geopm_time_real(&result);
        return result;
    }

    std::string time_curr_string(void)
    {
        char result[GEOPM_TIME_STRING_MAX];
        const int err = geopm_time_string(GEOPM_TIME_STRING_MAX, result);
        if (err != 0) {
            throw Exception("geopm_time_to_string() call failed",
                            err, __FILE__, __LINE__);
        }
        return result;
    }
}

extern "C"
{
    int geopm_time_zero(struct geopm_time_s *time)
    {
        *time = geopm::TimeZero::time_zero().time();
        return geopm::TimeZero::time_zero().error();
    }

    int geopm_time_real_to_iso_string(const struct geopm_time_s *time, int buf_size, char *buf)
    {
        static constexpr long NSEC_PER_SEC = 1000000000L;
        static constexpr size_t NSEC_STR_LEN = 10; // ".DDDDDDDDD"
        if (time == nullptr || buf == nullptr || buf_size <= 0 ||
            time->t.tv_nsec < 0 || time->t.tv_nsec >= NSEC_PER_SEC) {
            return EINVAL;
        }
        struct tm local = {};
        if (localtime_r(&(time->t.tv_sec), &local) == nullptr) {
            return EINVAL;
        }

        size_t buf_size_u = buf_size;
        char *buf_ptr = buf;
        const size_t date_len = strftime(buf_ptr, buf_size_u, "%FT%T", &local);
        if (date_len == 0 || date_len >= buf_size_u) {
            return EINVAL;
        }
        buf_size_u -= date_len;
        buf_ptr += date_len;

        if (buf_size_u <= NSEC_STR_LEN) {
            return EINVAL;
        }
        long nsec = time->t.tv_nsec;
        buf_ptr[0] = '.';
        for (size_t idx = NSEC_STR_LEN - 1; idx > 0; --idx) {
            buf_ptr[idx] = static_cast<char>('0' + (nsec % 10));
            nsec /= 10;
        }
        buf_ptr[NSEC_STR_LEN] = '\0';
        buf_size_u -= NSEC_STR_LEN;
        buf_ptr += NSEC_STR_LEN;

        const size_t tz_len = strftime(buf_ptr, buf_size_u, "%z", &local);
        if (tz_len == 0) {
            return EINVAL;
        }
        return 0;
    }
}
