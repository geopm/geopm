/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "LevelZeroIOGroup.hpp"

#include <cmath>

#include <iostream>
#include <string>
#include <sstream>
#include <numeric>
#include <algorithm>
#include <sched.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>

#include "geopm/IOGroup.hpp"
#include "Signal.hpp"
#include "DerivativeSignal.hpp"
#include "geopm/PlatformTopo.hpp"
#include "LevelZeroDevicePool.hpp"
#include "LevelZero.hpp"
#include "geopm/Exception.hpp"
#include "geopm/Agg.hpp"
#include "geopm/Helper.hpp"
#include "geopm_debug.hpp"
#include "geopm/SaveControl.hpp"

namespace geopm
{
    namespace
    {
        // Returns the value last given to set_sample().
        class ValueSignal : public Signal
        {
            public:
                ValueSignal()
                    : m_value(NAN)
                {
                }

                void setup_batch(void) override
                {
                }

                double sample(void) override
                {
                    return m_value;
                }

                double read(void) const override
                {
                    return m_value;
                }

                void set_sample(double value) override
                {
                    m_value = value;
                }

            private:
                double m_value;
        };

        // Level Zero timestamps stay unchanged while the device reports no
        // update.  Report nan_replace for those samples and keep them out of
        // the derivative history.  When the timestamp moves again it normally
        // catches up with the time that passed, so the derivative continues
        // across the gap.  If the activity across the gap is larger than the
        // time across it, time was lost (e.g. a timestamp reset held by the
        // device pool), so the derivative is restarted at this sample instead.
        // Each batch is processed when read_batch() calls set_sample(), so the
        // guard sees every batch even if the caller does not sample it.
        // read() applies the same guard to a separate, temporary history of
        // immediate reads.
        class StaleGuardSignal : public Signal
        {
            public:
                StaleGuardSignal(std::shared_ptr<Signal> time_sig,
                                 std::shared_ptr<Signal> y_sig,
                                 std::shared_ptr<Signal> derivative_sig,
                                 int num_sample_history,
                                 double sleep_time,
                                 double nan_replace)
                    : m_time_sig(std::move(time_sig))
                    , m_y_sig(std::move(y_sig))
                    , m_derivative_sig(std::move(derivative_sig))
                    , m_num_sample_history(num_sample_history)
                    , m_sleep_time(sleep_time)
                    , m_nan_replace(nan_replace)
                    , m_has_last_time(false)
                    , m_was_stale(false)
                    , m_last_time(NAN)
                    , m_last_signal(NAN)
                    , m_last_result(NAN)
                {
                }

                void setup_batch(void) override
                {
                    m_time_sig->setup_batch();
                    m_y_sig->setup_batch();
                    m_derivative_sig->setup_batch();
                }

                double sample(void) override
                {
                    return m_last_result;
                }

                double read(void) const override
                {
                    auto time_sig = std::make_shared<ValueSignal>();
                    auto y_sig = std::make_shared<ValueSignal>();
                    auto derivative_sig = std::make_shared<DerivativeSignal>(
                        time_sig, y_sig, m_num_sample_history, m_sleep_time,
                        m_nan_replace);
                    StaleGuardSignal guard(time_sig, y_sig, derivative_sig,
                                           m_num_sample_history, m_sleep_time,
                                           m_nan_replace);
                    guard.setup_batch();
                    double result = NAN;
                    for (int ii = 0; ii < m_num_sample_history; ++ii) {
                        // The active time read updates the timestamp, so read
                        // the signal before the time.
                        y_sig->set_sample(m_y_sig->read());
                        time_sig->set_sample(m_time_sig->read());
                        guard.set_sample(NAN);
                        result = guard.sample();
                        if (ii < m_num_sample_history - 1) {
                            usleep(m_sleep_time * 1e6);
                        }
                    }
                    return result;
                }

                // Called once per read_batch(), after the base signals have
                // their values for the batch.
                void set_sample(double) override
                {
                    double time = m_time_sig->sample();
                    bool is_stale = m_has_last_time && time == m_last_time;
                    if (is_stale) {
                        m_last_result = m_nan_replace;
                    }
                    else {
                        // m_last_time is still the last non-stale time.
                        double signal = m_y_sig->sample();
                        if (m_was_stale &&
                            signal - m_last_signal > time - m_last_time) {
                            m_derivative_sig->reset();
                            m_derivative_sig->sample();
                            m_last_result = m_nan_replace;
                        }
                        else {
                            m_last_result = m_derivative_sig->sample();
                        }
                        m_last_signal = signal;
                    }
                    m_was_stale = is_stale;
                    m_last_time = time;
                    m_has_last_time = true;
                }

            private:
                std::shared_ptr<Signal> m_time_sig;
                std::shared_ptr<Signal> m_y_sig;
                std::shared_ptr<Signal> m_derivative_sig;
                int m_num_sample_history;
                double m_sleep_time;
                double m_nan_replace;
                bool m_has_last_time;
                bool m_was_stale;
                double m_last_time;
                double m_last_signal;
                double m_last_result;
        };
    }

    const std::string LevelZeroIOGroup::M_PLUGIN_NAME = "LEVELZERO";
    const std::string LevelZeroIOGroup::M_NAME_PREFIX = M_PLUGIN_NAME + "::";

    LevelZeroIOGroup::LevelZeroIOGroup()
        : LevelZeroIOGroup(platform_topo(), levelzero_device_pool(), nullptr)
    {
    }

    // Set up mapping between signal and control names and corresponding indices
    LevelZeroIOGroup::LevelZeroIOGroup(const PlatformTopo &platform_topo,
                                       LevelZeroDevicePool &device_pool,
                                       std::shared_ptr<SaveControl> save_control_test)
        : m_platform_topo(platform_topo)
        , m_levelzero_device_pool(device_pool)
        , m_is_batch_read(false)
        , m_native_domain(device_pool.num_gpu(GEOPM_DOMAIN_GPU) == device_pool.num_gpu(GEOPM_DOMAIN_GPU_CHIP) ?
                          GEOPM_DOMAIN_GPU : GEOPM_DOMAIN_GPU_CHIP)
        , m_signal_available({{M_NAME_PREFIX + "GPU_CORE_FREQUENCY_STATUS", {
                                  "The current frequency of the GPU Compute Hardware.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_HERTZ,
                                  Agg::average,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      // Note: Only the domain index is changing
                                      //       here when signals are generated in
                                      //       the init function. Everything else
                                      //       is provided as part of this initial
                                      //       declaration and does not change per
                                      //       signal.
                                      return this->m_levelzero_device_pool.frequency_status(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_COMPUTE);
                                  },
                                  1e6
                                  }},
                              {M_NAME_PREFIX + "GPU_CORE_FREQUENCY_EFFICIENT", {
                                  "The efficient minimum frequency of the GPU Compute Hardware.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_HERTZ,
                                  Agg::average,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.frequency_efficient(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_COMPUTE);
                                  },
                                  1e6
                                  }},
                              {M_NAME_PREFIX + "GPU_CORE_FREQUENCY_MAX_AVAIL", {
                                  "The maximum supported frequency of the GPU Compute Hardware.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_HERTZ,
                                  Agg::expect_same,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.frequency_max(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_COMPUTE);
                                  },
                                  1e6
                                  }},
                              {M_NAME_PREFIX + "GPU_CORE_FREQUENCY_MIN_AVAIL", {
                                  "The minimum supported frequency of the GPU Compute Hardware.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_HERTZ,
                                  Agg::expect_same,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.frequency_min(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_COMPUTE);
                                  },
                                  1e6
                                  }},
                              {M_NAME_PREFIX + "GPU_CORE_FREQUENCY_STEP", {
                                  "The compute domain frequency step size.\n"
                                  "The average step size is provided in the case where the step size is variable.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_HERTZ,
                                  Agg::expect_same,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.frequency_step(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_COMPUTE);
                                  },
                                  1e6
                                  }},
                              {M_NAME_PREFIX + "GPU_CORE_FREQUENCY_MAX_CONTROL", {
                                  "The maximum frequency request for the GPU Compute Hardware.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_HERTZ,
                                  Agg::expect_same,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.frequency_range(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_COMPUTE).second;
                                  },
                                  1e6
                                  }},
                              {M_NAME_PREFIX + "GPU_CORE_THROTTLE_REASONS", {
                                  "GPU Compute Hardware throttle reasons.  See oneAPI Level Zero Sysman Spec for decoding",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_NONE,
                                  Agg::integer_bitwise_or,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_integer,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.frequency_throttle_reasons(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_COMPUTE);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_CORE_ENERGY", {
                                  "GPU Compute Hardware Domain chip energy.",
                                  m_native_domain,
                                  M_UNITS_JOULES,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_MONOTONE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.energy(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1 / 1e6
                                  }},
                              {M_NAME_PREFIX + "GPU_CORE_FREQUENCY_MIN_CONTROL", {
                                  "The minimum frequency request for the GPU Compute Hardware.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_HERTZ,
                                  Agg::expect_same,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.frequency_range(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_COMPUTE).first;
                                  },
                                  1e6
                                  }},
                              {M_NAME_PREFIX + "GPU_CORE_ENERGY_TIMESTAMP", {
                                  "GPU compute hardware domain energy timestamp."
                                  "\nBatch use only - value cached on LEVELZERO::GPU_CORE_ENERGY read",
                                  m_native_domain,
                                  M_UNITS_SECONDS,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_MONOTONE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.energy_timestamp(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1 / 1e6
                                  }},
                              {M_NAME_PREFIX + "GPU_ENERGY", {
                                  "GPU energy",
                                  GEOPM_DOMAIN_GPU,
                                  M_UNITS_JOULES,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_MONOTONE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.energy(
                                                   GEOPM_DOMAIN_GPU,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1 / 1e6
                                  }},
                              {M_NAME_PREFIX + "GPU_ENERGY_TIMESTAMP", {
                                  "Timestamp for the GPU energy read."
                                  "\nBatch use only - value is updated on LEVELZERO::GPU_ENERGY read.",
                                  GEOPM_DOMAIN_GPU,
                                  M_UNITS_SECONDS,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_MONOTONE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.energy_timestamp(
                                                   GEOPM_DOMAIN_GPU,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1 / 1e6
                                  }},
                              {M_NAME_PREFIX + "GPU_UNCORE_FREQUENCY_STATUS", {
                                  "The current frequency of the GPU Memory Hardware.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_HERTZ,
                                  Agg::average,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.frequency_status(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_MEMORY);
                                  },
                                  1e6
                                  }},
                              {M_NAME_PREFIX + "GPU_UNCORE_FREQUENCY_MAX_AVAIL", {
                                  "The maximum supported frequency of the GPU Memory Hardware.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_HERTZ,
                                  Agg::expect_same,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.frequency_max(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_MEMORY);
                                  },
                                  1e6
                                  }},
                              {M_NAME_PREFIX + "GPU_UNCORE_FREQUENCY_MIN_AVAIL", {
                                  "The minimum supported frequency of the GPU Memory Hardware.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_HERTZ,
                                  Agg::expect_same,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.frequency_min(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_MEMORY);
                                  },
                                  1e6
                                  }},
                              {M_NAME_PREFIX + "GPU_POWER_LIMIT_DEFAULT", {
                                  "Default power limit of the GPU.",
                                  GEOPM_DOMAIN_GPU,
                                  M_UNITS_WATTS,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.power_limit_tdp(
                                                   GEOPM_DOMAIN_GPU,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1 / 1e3
                                  }},
                              {M_NAME_PREFIX + "GPU_POWER_LIMIT_MIN_AVAIL", {
                                  "The minimum supported power limit.",
                                  GEOPM_DOMAIN_GPU,
                                  M_UNITS_WATTS,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.power_limit_min(
                                                   GEOPM_DOMAIN_GPU,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1 / 1e3
                                  }},
                              {M_NAME_PREFIX + "GPU_POWER_LIMIT_MAX_AVAIL", {
                                  "The maximum supported power limit.",
                                  GEOPM_DOMAIN_GPU,
                                  M_UNITS_WATTS,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.power_limit_max(
                                                   GEOPM_DOMAIN_GPU,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1 / 1e3
                                  }},
                              {M_NAME_PREFIX + "GPU_ACTIVE_TIME", {
                                  "Time that this resource is actively running a workload."
                                  "\nSee the Intel oneAPI Level Zero Sysman documentation for more info.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_SECONDS,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_MONOTONE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.active_time(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_ACTIVE_TIME_TIMESTAMP", {
                                  "The timestamp for the LEVELZERO::GPU_ACTIVE_TIME."
                                  "\nBatch use only - value is updated on LEVELZERO::GPU_ACTIVE_TIME read."
                                  "\nThe value can repeat between reads when the device does not update it."
                                  "\nSee the Intel oneAPI Level Zero Sysman documentation for more info.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_SECONDS,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_MONOTONE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.active_time_timestamp(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_CORE_ACTIVE_TIME", {
                                  "Time that the GPU compute engines (EUs) are actively running a workload."
                                  "\nSee the Intel oneAPI Level Zero Sysman documentation for more info.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_SECONDS,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_MONOTONE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.active_time(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_COMPUTE);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_CORE_ACTIVE_TIME_TIMESTAMP", {
                                  "The timestamp for the LEVELZERO::GPU_CORE_ACTIVE_TIME signal read."
                                  "\nBatch use only - value is updated on LEVELZERO::GPU_CORE_ACTIVE_TIME read."
                                  "\nThe value can repeat between reads when the device does not update it."
                                  "\nSee the Intel oneAPI Level Zero Sysman documentation for more info.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_SECONDS,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_MONOTONE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.active_time_timestamp(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_COMPUTE);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_UNCORE_ACTIVE_TIME", {
                                  "Time that the GPU copy engines are actively running a workload."
                                  "\nSee the Intel oneAPI Level Zero Sysman documentation for more info.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_SECONDS,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_MONOTONE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.active_time(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_MEMORY);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_UNCORE_ACTIVE_TIME_TIMESTAMP", {
                                  "The timestamp for the LEVELZERO::GPU_UNCORE_ACTIVE_TIME signal read."
                                  "\nBatch use only - value is updated on LEVELZERO::GPU_UNCORE_ACTIVE_TIME read."
                                  "\nThe value can repeat between reads when the device does not update it."
                                  "\nSee the Intel oneAPI Level Zero Sysman documentation for more info.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_SECONDS,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_MONOTONE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.active_time_timestamp(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_MEMORY);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_CORE_PERFORMANCE_FACTOR", {
                                  "Performance Factor of the GPU Compute Hardware Domain.\n"
                                  "Expresses a trade-off between energy provided to the GPU compute hardware and the supporting units",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_NONE,
                                  Agg::average,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.performance_factor(
                                                                  GEOPM_DOMAIN_GPU_CHIP,
                                                                  domain_idx,
                                                                  geopm::LevelZero::M_DOMAIN_COMPUTE);
                                  },
                                  .01
                                  }},
                              {M_NAME_PREFIX + "GPU_CORE_TEMPERATURE_MAXIMUM", {
                                  "The maximum measured temperature across all sensors in the GPU accelerator.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_CELSIUS,
                                  Agg::max,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.temperature_max(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_COMPUTE);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_MEMORY_TEMPERATURE_MAXIMUM", {
                                  "The maximum measured temperature across all sensors in the GPU memory.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_CELSIUS,
                                  Agg::max,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.temperature_max(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_MEMORY);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_RAS_RESET_COUNT_CORRECTABLE", {
                                  "Number of accelerator engine resets by the driver.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_NONE,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.ras_reset_count_correctable(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_RAS_PROGRAMMING_ERRCOUNT_CORRECTABLE", {
                                  "Number of hardware exceptions generated by the hardware.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_NONE,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.ras_programming_errcount_correctable(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_RAS_DRIVER_ERRCOUNT_CORRECTABLE", {
                                  "Number of low level driver communication errors.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_NONE,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.ras_driver_errcount_correctable(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_RAS_COMPUTE_ERRCOUNT_CORRECTABLE", {
                                  "Number of errors in compute accelerator hardware.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_NONE,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.ras_compute_errcount_correctable(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_RAS_NONCOMPUTE_ERRCOUNT_CORRECTABLE", {
                                  "Number of errors in fixed-function accelerator hardware.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_NONE,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.ras_noncompute_errcount_correctable(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_RAS_CACHE_ERRCOUNT_CORRECTABLE", {
                                  "Number of errors in caches.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_NONE,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.ras_cache_errcount_correctable(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_RAS_DISPLAY_ERRCOUNT_CORRECTABLE", {
                                  "Number of errors in display.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_NONE,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.ras_display_errcount_correctable(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_RAS_RESET_COUNT_UNCORRECTABLE", {
                                  "Number of accelerator engine resets by the driver.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_NONE,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.ras_reset_count_uncorrectable(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_RAS_PROGRAMMING_ERRCOUNT_UNCORRECTABLE", {
                                  "Number of hardware exceptions generated by the hardware.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_NONE,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.ras_programming_errcount_uncorrectable(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_RAS_DRIVER_ERRCOUNT_UNCORRECTABLE", {
                                  "Number of low level driver communication errors.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_NONE,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.ras_driver_errcount_uncorrectable(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_RAS_COMPUTE_ERRCOUNT_UNCORRECTABLE", {
                                  "Number of errors in compute accelerator hardware.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_NONE,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.ras_compute_errcount_uncorrectable(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_RAS_NONCOMPUTE_ERRCOUNT_UNCORRECTABLE", {
                                  "Number of errors in fixed-function accelerator hardware.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_NONE,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.ras_noncompute_errcount_uncorrectable(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_RAS_CACHE_ERRCOUNT_UNCORRECTABLE", {
                                  "Number of errors in caches.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_NONE,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.ras_cache_errcount_uncorrectable(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "GPU_RAS_DISPLAY_ERRCOUNT_UNCORRECTABLE", {
                                  "Number of errors in display.",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_NONE,
                                  Agg::sum,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.ras_display_errcount_uncorrectable(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   geopm::LevelZero::M_DOMAIN_ALL);
                                  },
                                  1
                                  }},
                              {M_NAME_PREFIX + "METRIC:XVE_ACTIVE", {
                                  //TODO: pull from L0 metrics programmatically
                                  "Percentage of time in which at least one pipe is active in XVE",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_NONE,
                                  Agg::average,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.metric_sample(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   "XVE_ACTIVE");
                                  },
                                  .01
                                  }},
                              {M_NAME_PREFIX + "METRIC:XVE_STALL", {
                                  //TODO: pull from L0 metrics programmatically
                                  "Percentage of time in which any threads are loaded but not even a single pipe is active in XVE",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_NONE,
                                  Agg::average,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.metric_sample(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   "XVE_STALL");
                                  },
                                  .01
                                  }},
                              {M_NAME_PREFIX + "METRIC:NUM_REPORTS", {
                                  //TODO: pull from L0 metrics programmatically
                                  "Number of Level Zero Tools reports processed this sample",
                                  GEOPM_DOMAIN_GPU_CHIP,
                                  M_UNITS_NONE,
                                  Agg::average,
                                  IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                                  string_format_double,
                                  {},
                                  [this](unsigned int domain_idx) -> double
                                  {
                                      return this->m_levelzero_device_pool.metric_sample(
                                                   GEOPM_DOMAIN_GPU_CHIP,
                                                   domain_idx,
                                                   "NUM_REPORTS");
                                  },
                                  1
                                  }},
                             })
        , m_control_available({{M_NAME_PREFIX + "GPU_CORE_FREQUENCY_MIN_CONTROL", {
                                    "Sets the minimum frequency request for the GPU Compute Hardware.",
                                    {},
                                    GEOPM_DOMAIN_GPU_CHIP,
                                    M_UNITS_HERTZ,
                                    Agg::expect_same,
                                    string_format_double
                                    }},
                               {M_NAME_PREFIX + "GPU_CORE_FREQUENCY_MAX_CONTROL", {
                                    "Sets the maximum frequency request for the GPU Compute Hardware.",
                                    {},
                                    GEOPM_DOMAIN_GPU_CHIP,
                                    M_UNITS_HERTZ,
                                    Agg::expect_same,
                                    string_format_double
                                    }},
                               {M_NAME_PREFIX + "GPU_CORE_PERFORMANCE_FACTOR_CONTROL", {
                                    "Performance Factor of the GPU Compute Hardware Domain.\n"
                                    "Expresses a trade-off between energy provided to the GPU compute hardware and the supporting units",
                                    {},
                                    GEOPM_DOMAIN_GPU_CHIP,
                                    M_UNITS_NONE,
                                    Agg::average,
                                    string_format_double
                                    }}
                              })
        , m_special_signal_set({M_NAME_PREFIX + "GPU_ENERGY",
                                M_NAME_PREFIX + "GPU_CORE_ENERGY",
                                M_NAME_PREFIX + "GPU_ACTIVE_TIME",
                                M_NAME_PREFIX + "GPU_CORE_ACTIVE_TIME",
                                M_NAME_PREFIX + "GPU_UNCORE_ACTIVE_TIME"})
        , m_derivative_signal_map ({
            {M_NAME_PREFIX + "GPU_POWER",
                    {"Average GPU power over 40 ms or 8 control loop iterations."
                     "  Derivative signal based on LEVELZERO::GPU_ENERGY.",
                     M_NAME_PREFIX + "GPU_ENERGY",
                     M_NAME_PREFIX + "GPU_ENERGY_TIMESTAMP",
                     M_UNITS_WATTS,
                     Agg::sum,
                     IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                     NAN,
                     false}},
            {M_NAME_PREFIX + "GPU_CORE_POWER",
                    {"Average GPU power over 40 ms or 8 control loop iterations",
                    M_NAME_PREFIX + "GPU_CORE_ENERGY",
                    M_NAME_PREFIX + "GPU_CORE_ENERGY_TIMESTAMP",
                    M_UNITS_WATTS,
                    Agg::sum,
                    IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                    NAN,
                    false}},
            {M_NAME_PREFIX + "GPU_UTILIZATION",
                    {"Utilization of all GPU engines. Level Zero logical engines may map to the same hardware,"
                     " resulting in a reduced signal range (i.e. less than 0 to 1) in some cases."
                     "\nReports 0 while the underlying timestamp is not updated by the device."
                     "\nSee the LevelZero Sysman Engine documentation for more info.",
                     M_NAME_PREFIX + "GPU_ACTIVE_TIME",
                     M_NAME_PREFIX + "GPU_ACTIVE_TIME_TIMESTAMP",
                     M_UNITS_NONE,
                     Agg::average,
                     IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                     0,
                     true}},
            {M_NAME_PREFIX + "GPU_CORE_UTILIZATION",
                    {"Utilization of the GPU Compute engines (EUs). Level Zero logical engines may map to the same hardware,"
                     " resulting in a reduced signal range (i.e. less than 0 to 1) in some cases."
                     "\nReports 0 while the underlying timestamp is not updated by the device."
                     "\nSee the LevelZero Sysman Engine documentation for more info.",
                     M_NAME_PREFIX + "GPU_CORE_ACTIVE_TIME",
                     M_NAME_PREFIX + "GPU_CORE_ACTIVE_TIME_TIMESTAMP",
                     M_UNITS_NONE,
                     Agg::average,
                     IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                     0,
                     true}},
            {M_NAME_PREFIX + "GPU_UNCORE_UTILIZATION",
                    {"Utilization of the GPU Copy engines. Level Zero logical engines may map to the same hardware,"
                     " resulting in a reduced signal range (i.e. less than 0 to 1) in some cases."
                     "\nReports 0 while the underlying timestamp is not updated by the device."
                     "\nSee the LevelZero Sysman Engine documentation for more info.",
                     M_NAME_PREFIX + "GPU_UNCORE_ACTIVE_TIME",
                     M_NAME_PREFIX + "GPU_UNCORE_ACTIVE_TIME_TIMESTAMP",
                     M_UNITS_NONE,
                     Agg::average,
                     IOGroup::M_SIGNAL_BEHAVIOR_VARIABLE,
                     0,
                     true}},
        })
        , m_frequency_range(m_platform_topo.num_domain(GEOPM_DOMAIN_GPU_CHIP), std::make_pair(0, 0))
        , m_perf_factor(m_platform_topo.num_domain(GEOPM_DOMAIN_GPU_CHIP), 0.5)
        , m_mock_save_ctl(std::move(save_control_test))
    {
        std::vector <std::string> unsupported_signal_names;
        m_is_perf_factor_enabled = false;
        m_is_metric_checked = false;
        try {
            m_levelzero_device_pool.performance_factor(GEOPM_DOMAIN_GPU_CHIP, 0, LevelZero::M_DOMAIN_COMPUTE);
            m_is_perf_factor_enabled = true;
        }
        catch (const geopm::Exception &ex) {
        }

        // populate signals for each domain
        for (auto &sv : m_signal_available) {
            // Probing a metric signal needs zeInit(), so check_metric_signals() does it on demand
            bool is_metric = sv.first.find(":METRIC:") != std::string::npos;
            std::vector<std::shared_ptr<Signal> > result;
            for (int domain_idx = 0;
                 domain_idx < m_platform_topo.num_domain(signal_domain_type(sv.first));
                 ++domain_idx) {
                try {
                    if (sv.first.find("_PERFORMANCE_") != std::string::npos && !m_is_perf_factor_enabled) {
                        unsupported_signal_names.push_back(sv.first);
                        break;
                    }
                    // Skip the RAS counters because they are very slow
                    // (0.5 seconds to read each).
                    // Non-metric signals are homogeneous, so only chip 0 is
                    // probed.
                    if (domain_idx == 0 && !is_metric && sv.first.find("_RAS_") == std::string::npos) {
                        double init_setting = sv.second.m_devpool_func(domain_idx);
                        if (init_setting == -1) {
                            unsupported_signal_names.push_back(sv.first);
                            break;
                        }
                    }
                    std::shared_ptr<Signal> signal =
                            std::make_shared<LevelZeroSignal>(sv.second.m_devpool_func,
                                                              domain_idx,
                                                              sv.second.m_scalar);
                    result.push_back(std::move(signal));
                }
                catch (const geopm::Exception &ex) {
                    if (ex.err_value() != GEOPM_ERROR_RUNTIME &&
                        ex.err_value() != GEOPM_ERROR_INVALID) {
                        throw;
                    }
                    unsupported_signal_names.push_back(sv.first);
                    break;
                }
            }
            sv.second.m_signals = std::move(result);
        }

        for (const auto &name : unsupported_signal_names) {
            m_signal_available.erase(name);
            m_control_available.erase(name);
        }

        register_derivative_signals();

        register_signal_alias("GPU_CORE_FREQUENCY_STATUS", M_NAME_PREFIX + "GPU_CORE_FREQUENCY_STATUS");
        register_signal_alias("GPU_ENERGY", M_NAME_PREFIX + "GPU_ENERGY");
        register_signal_alias("GPU_POWER", M_NAME_PREFIX + "GPU_POWER");
        register_signal_alias("GPU_CORE_ENERGY", M_NAME_PREFIX + "GPU_CORE_ENERGY");
        register_signal_alias("GPU_CORE_POWER", M_NAME_PREFIX + "GPU_CORE_POWER");
        register_signal_alias("GPU_UTILIZATION", M_NAME_PREFIX + "GPU_UTILIZATION");
        register_signal_alias("GPU_CORE_ACTIVITY", M_NAME_PREFIX + "GPU_CORE_UTILIZATION");
        register_signal_alias("GPU_UNCORE_ACTIVITY", M_NAME_PREFIX + "GPU_UNCORE_UTILIZATION");
        register_signal_alias("GPU_CORE_FREQUENCY_MIN_AVAIL",
                              M_NAME_PREFIX + "GPU_CORE_FREQUENCY_MIN_AVAIL");
        register_signal_alias("GPU_CORE_FREQUENCY_STEP",
                              M_NAME_PREFIX + "GPU_CORE_FREQUENCY_STEP");
        register_signal_alias("GPU_CORE_FREQUENCY_MAX_AVAIL",
                              M_NAME_PREFIX + "GPU_CORE_FREQUENCY_MAX_AVAIL");
        register_signal_alias("GPU_CORE_FREQUENCY_MIN_CONTROL",
                              M_NAME_PREFIX + "GPU_CORE_FREQUENCY_MIN_CONTROL");
        register_signal_alias("GPU_CORE_FREQUENCY_MAX_CONTROL",
                              M_NAME_PREFIX + "GPU_CORE_FREQUENCY_MAX_CONTROL");
        register_signal_alias("GPU_RAS_COMPUTE_ERRCOUNT_CORRECTABLE", M_NAME_PREFIX + "GPU_RAS_COMPUTE_ERRCOUNT_CORRECTABLE");
        register_signal_alias("GPU_RAS_NONCOMPUTE_ERRCOUNT_CORRECTABLE", M_NAME_PREFIX + "GPU_RAS_NONCOMPUTE_ERRCOUNT_CORRECTABLE");
        register_signal_alias("GPU_RAS_COMPUTE_ERRCOUNT_UNCORRECTABLE", M_NAME_PREFIX + "GPU_RAS_COMPUTE_ERRCOUNT_UNCORRECTABLE");
        register_signal_alias("GPU_RAS_NONCOMPUTE_ERRCOUNT_UNCORRECTABLE", M_NAME_PREFIX + "GPU_RAS_NONCOMPUTE_ERRCOUNT_UNCORRECTABLE");

        // Used for control trimming and save/restore.  See man page for more info.
        register_signal_alias(M_NAME_PREFIX + "GPU_CORE_PERFORMANCE_FACTOR_CONTROL",
                              M_NAME_PREFIX + "GPU_CORE_PERFORMANCE_FACTOR");

        // populate tracking structure for L0 metrics
        for (int domain_idx = 0; domain_idx <
             m_platform_topo.num_domain(GEOPM_DOMAIN_GPU_CHIP); ++domain_idx) {
            m_metric_signal_pushed.push_back(false);
        }

        // populate controls for each domain
        for (auto &sv : m_control_available) {
            std::vector<std::shared_ptr<control_s> > result;
            for (int domain_idx = 0;
                 domain_idx < m_platform_topo.num_domain(control_domain_type(sv.first));
                 ++domain_idx) {
                std::shared_ptr<control_s> ctrl = std::make_shared<control_s>(control_s{0, false});
                result.push_back(std::move(ctrl));
            }
            sv.second.m_controls = std::move(result);
        }

        // Cache the initial min and max frequencies
        save_control();

        //check the ability to write all controls
        std::vector <std::string> unsupported_control_names;
        for (auto &sv : m_control_available) {
            try {
                double init_setting = NAN;
                // read the default setting of the control from the corrolary signal
                if (is_valid_signal(sv.first) &&
                    signal_domain_type(sv.first) == control_domain_type(sv.first)) {
                    for (int domain_idx = 0;
                         domain_idx < m_platform_topo.num_domain(control_domain_type(sv.first));
                         ++domain_idx) {
                        init_setting = read_signal(sv.first, control_domain_type(sv.first), domain_idx);

                        //Try to write the signals
                        write_control(sv.first, control_domain_type(sv.first), domain_idx, init_setting);
                    }
                }
            }
            catch (const geopm::Exception &ex) {
                if (ex.err_value() != GEOPM_ERROR_RUNTIME &&
                    ex.err_value() != GEOPM_ERROR_INVALID) {
                    throw;
                }
                unsupported_control_names.push_back(sv.first);
            }
        }

        for (const auto &name : unsupported_control_names) {
            m_control_available.erase(name);
        }

        restore_control();

        register_control_alias("GPU_CORE_FREQUENCY_MIN_CONTROL",
                              M_NAME_PREFIX + "GPU_CORE_FREQUENCY_MIN_CONTROL");
        register_control_alias("GPU_CORE_FREQUENCY_MAX_CONTROL",
                               M_NAME_PREFIX + "GPU_CORE_FREQUENCY_MAX_CONTROL");

    }

    void LevelZeroIOGroup::register_derivative_signals(void) {
        int derivative_window = 8;
        double sleep_time = 0.005;

        for (const auto &ds : m_derivative_signal_map) {
            auto read_it = m_signal_available.find(ds.second.m_base_name);
            auto time_it = m_signal_available.find(ds.second.m_time_name);
            if (read_it != m_signal_available.end()
                && time_it != m_signal_available.end()) {
                auto readings = read_it->second.m_signals;
                int domain = read_it->second.m_domain_type;
                int num_domain = m_platform_topo.num_domain(domain);
                GEOPM_DEBUG_ASSERT(num_domain == (int)readings.size(),
                                   "size of domain for " + ds.second.m_base_name +
                                   " does not match number of signals available.");

                auto time_sig = time_it->second.m_signals;
                GEOPM_DEBUG_ASSERT(time_it->second.m_domain_type == domain,
                                   "domain for " + ds.second.m_time_name +
                                   " does not match " + ds.second.m_base_name);

                std::vector<std::shared_ptr<Signal> > result(num_domain);
                for (int domain_idx = 0; domain_idx < num_domain; ++domain_idx) {
                    auto read = readings[domain_idx];
                    auto time = time_sig[domain_idx];
                    std::shared_ptr<Signal> derivative =
                        std::make_shared<DerivativeSignal>(time, read,
                                                           derivative_window,
                                                           sleep_time,
                                                           ds.second.m_nan_replace);
                    if (ds.second.m_replace_when_stale) {
                        derivative = std::make_shared<StaleGuardSignal>(
                            time, read, derivative, derivative_window,
                            sleep_time, ds.second.m_nan_replace);
                    }
                    result[domain_idx] = derivative;
                }
                m_signal_available[ds.first] = {ds.second.m_description,
                                                domain,
                                                ds.second.m_units,
                                                ds.second.m_agg_function,
                                                ds.second.m_behavior,
                                                format_function(ds.second.m_base_name),
                                                std::move(result),
                                                nullptr,
                                                1};

            }
        }
    }

    void LevelZeroIOGroup::check_metric_signals(void) const
    {
        if (m_is_metric_checked) {
            return;
        }
        m_is_metric_checked = true;
        m_levelzero_device_pool.metric_init();

        // Level Zero metric (ZET) initialization is per GPU chip, so a metric
        // signal is probed on every chip.  GEOPM signal availability is per
        // name, so one unsupported chip disables the signal node-wide.
        std::vector<std::string> unsupported_signal_names;
        for (const auto &sv : m_signal_available) {
            if (sv.first.find(":METRIC:") == std::string::npos) {
                continue;
            }
            for (int domain_idx = 0;
                 domain_idx < m_platform_topo.num_domain(sv.second.m_domain_type);
                 ++domain_idx) {
                bool is_supported = true;
                try {
                    is_supported = sv.second.m_devpool_func(domain_idx) != -1;
                }
                catch (const geopm::Exception &ex) {
                    if (ex.err_value() != GEOPM_ERROR_RUNTIME &&
                        ex.err_value() != GEOPM_ERROR_INVALID) {
                        throw;
                    }
                    is_supported = false;
                }
                if (!is_supported) {
#ifdef GEOPM_DEBUG
                    if (domain_idx != 0) {
                        std::cerr << "Warning: <geopm> LevelZeroIOGroup: disabling "
                                  << sv.first << " on all GPU chips because chip "
                                  << domain_idx << " does not support Level Zero metrics."
                                  << std::endl;
                    }
#endif
                    unsupported_signal_names.push_back(sv.first);
                    break;
                }
            }
        }
        for (const auto &name : unsupported_signal_names) {
            m_signal_available.erase(name);
        }
    }

    // Extract the set of all signal names from the index map
    std::set<std::string> LevelZeroIOGroup::signal_names(void) const
    {
        check_metric_signals();
        std::set<std::string> result;
        for (const auto &sv : m_signal_available) {
            result.insert(sv.first);
        }
        return result;
    }

    // Extract the set of all control names from the index map
    std::set<std::string> LevelZeroIOGroup::control_names(void) const
    {
        std::set<std::string> result;
        for (const auto &sv : m_control_available) {
            result.insert(sv.first);
        }
        return result;
    }

    // Check signal name using index map
    bool LevelZeroIOGroup::is_valid_signal(const std::string &signal_name) const
    {
        return m_signal_available.find(signal_name) != m_signal_available.end();
    }

    // Check control name using index map
    bool LevelZeroIOGroup::is_valid_control(const std::string &control_name) const
    {
        return m_control_available.find(control_name) != m_control_available.end();
    }

    // Return domain for all valid signals
    int LevelZeroIOGroup::signal_domain_type(const std::string &signal_name) const
    {
        int result = GEOPM_DOMAIN_INVALID;
        auto it = m_signal_available.find(signal_name);
        if (it != m_signal_available.end()) {
            result = it->second.m_domain_type;
        }
        return result;
    }

    // Return domain for all valid controls
    int LevelZeroIOGroup::control_domain_type(const std::string &control_name) const
    {
        int result = GEOPM_DOMAIN_INVALID;
        auto it = m_control_available.find(control_name);
        if (it != m_control_available.end()) {
            result = it->second.m_domain_type;
        }
        return result;
    }

    // Mark the given signal to be read by read_batch()
    int LevelZeroIOGroup::push_signal(const std::string &signal_name,
                                      int domain_type, int domain_idx)
    {
        if (signal_name.find(":METRIC:") != std::string::npos) {
            check_metric_signals();
        }
        if (!is_valid_signal(signal_name)) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) +
                            ": signal_name " + signal_name +
                            " not valid for LevelZeroIOGroup.",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        if (domain_type != signal_domain_type(signal_name)) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) +
                            ": " + signal_name + ": domain_type must be " +
                            std::to_string(signal_domain_type(signal_name)),
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        if (domain_idx < 0 ||
            domain_idx >= m_platform_topo.num_domain(
                                          signal_domain_type(signal_name))) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) +
                            ": domain_idx out of range.",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        if (m_is_batch_read) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) +
                            ": cannot push signal after call to read_batch().",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }

        int result = -1;

        if ((signal_name.find(":METRIC:") != std::string::npos ) && //||
            //m_metric_alias_set.find(signal_name) != m_metric_alias_set.end()) &&
            domain_type == GEOPM_DOMAIN_GPU_CHIP) {

            m_metric_signal_pushed.at(domain_idx) = true;
        }

        // Guarantee base signal was pushed before any timestamp signals
        if (string_ends_with(signal_name, "_TIMESTAMP")) {
            std::string base_signal_name = signal_name.substr(
                0, signal_name.length() - strlen("_TIMESTAMP"));

            std::shared_ptr<Signal> base_signal = m_signal_available.at(
                base_signal_name).m_signals.at(domain_idx);
            if (std::find(m_signal_pushed.begin(), m_signal_pushed.end(),
                          base_signal) == m_signal_pushed.end()) {
                push_signal(base_signal_name, domain_type, domain_idx);
            }
        }

        std::shared_ptr<Signal> signal = m_signal_available.at(
                                         signal_name).m_signals.at(domain_idx);

        // Check if signal was already pushed.
        size_t signal_off = std::find(m_signal_pushed.begin(), m_signal_pushed.end(),
                                      signal) -  m_signal_pushed.begin();
        if (signal_off == m_signal_pushed.size()) {
            // If not pushed, add to pushed signals and configure for batch reads
            result = m_signal_pushed.size();
            m_signal_pushed.push_back(signal);
            signal->setup_batch();

            if (m_special_signal_set.find(signal_name) != m_special_signal_set.end()) {
                push_signal(signal_name + "_TIMESTAMP", domain_type, domain_idx);
            }
        }
        else {
            result = signal_off;
        }

        // Push signals related to derivative signals
        auto derivative_it = m_derivative_signal_map.find(signal_name);
        if (derivative_it != m_derivative_signal_map.end()) {
            //Add derivative signals to the skip list
            m_derivative_signal_pushed_set.insert(result);
            //push associated signals
            push_signal(derivative_it->second.m_base_name, domain_type, domain_idx);
            push_signal(derivative_it->second.m_time_name, domain_type, domain_idx);
        }

        return result;
    }

    // Mark the given control to be written by write_batch()
    int LevelZeroIOGroup::push_control(const std::string &control_name,
                                       int domain_type, int domain_idx)
    {
        if (!is_valid_control(control_name)) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) +
                            ": control_name " + control_name +
                            " not valid for LevelZeroIOGroup",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        if (domain_type != control_domain_type(control_name)) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) +
                            ": " + control_name + ": domain_type must be " +
                            std::to_string(control_domain_type(control_name)),
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        if (domain_idx < 0 ||
            domain_idx >= m_platform_topo.num_domain(domain_type)) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) +
                            ": domain_idx out of range.",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }

        int result = -1;
        bool is_found = false;
        std::shared_ptr<control_s> control = m_control_available.at(
                                             control_name).m_controls.at(domain_idx);

        // Check if control was already pushed
        for (size_t ii = 0; !is_found && ii < m_control_pushed.size(); ++ii) {
            // same location means this control or its alias was already pushed
            if (m_control_pushed[ii] == control) {
                result = ii;
                is_found = true;
            }
        }
        if (!is_found) {
            // If not pushed, add to pushed control
            result = m_control_pushed.size();
            m_control_pushed.push_back(std::move(control));
        }

        return result;
    }

    // Parse and update saved values for signals
    void LevelZeroIOGroup::read_batch(void)
    {
        m_is_batch_read = true;

        // Snapshot the metrics gathered by the background sampling thread for
        // each pushed chip (draining happens continuously in that thread,
        // independent of this controller loop).
        for (int domain_idx = 0; domain_idx <
             m_platform_topo.num_domain(GEOPM_DOMAIN_GPU_CHIP); ++domain_idx) {
            if (m_metric_signal_pushed.at(domain_idx)) {
                m_levelzero_device_pool.metric_read(GEOPM_DOMAIN_GPU_CHIP, domain_idx);
            }
        }

        // Derivative signals are comprised of base signals, and thus cannot be
        // read directly.  The base signals are automatically pushed when a
        // derivative signal is requested, after the derivative signal.  Update
        // all base signals first so derivative signals see this batch.
        for (size_t ii = 0; ii < m_signal_pushed.size(); ++ii) {
            if (m_derivative_signal_pushed_set.find(ii) == m_derivative_signal_pushed_set.end()) {
                m_signal_pushed[ii]->set_sample(m_signal_pushed[ii]->read());
            }
        }
        for (int ii : m_derivative_signal_pushed_set) {
            m_signal_pushed[ii]->set_sample(NAN);
        }
    }

    // Write all controls that have been pushed and adjusted
    void LevelZeroIOGroup::write_batch(void)
    {
        // If there are any two controls that have an ordering requirement, the retry logic in this
        // loop enables them to be written in the proper order.
        // This situation arises due to requirements of minimum settings being less than maximum settings.
        bool do_throw = false;
        bool do_retry = false;
        do {
            // Loop provides one retry attempt.  Setting do_retry to false after the first
            // attempt will end loop after second attempt.
            if (do_throw) {
                do_retry = false;
            }
            for (auto &sv : m_control_available) {
                for (unsigned int domain_idx = 0;
                     domain_idx < sv.second.m_controls.size(); ++domain_idx) {
                    if (sv.second.m_controls.at(domain_idx)->m_is_adjusted) {
                        try{
                            write_control(sv.first, sv.second.m_domain_type, domain_idx,
                                          sv.second.m_controls.at(domain_idx)->m_setting);
                            sv.second.m_controls.at(domain_idx)->m_is_adjusted = false;
                        }
                        catch (...) {
                            if (do_throw) {
                                throw;
                            }
                            do_retry = true;
                        }
                    }
                }
            }
            do_throw = true;
        } while (do_retry);
    }

    // Return the latest value read by read_batch()
    double LevelZeroIOGroup::sample(int batch_idx)
    {
        if (batch_idx < 0 || batch_idx >= (int)m_signal_pushed.size()) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) +
                            ": batch_idx " + std::to_string(batch_idx) +
                            " out of range", GEOPM_ERROR_INVALID,
                            __FILE__, __LINE__);

        }
        //Not strictly necessary, but keeping to enforce general
        //flow of read_batch followed by sample.
        if (!m_is_batch_read) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) +
                            ": signal has not been read.",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }

        return m_signal_pushed[batch_idx]->sample();
    }

    // Save a setting to be written by a future write_batch()
    void LevelZeroIOGroup::adjust(int batch_idx, double setting)
    {
        if (batch_idx < 0 || (unsigned)batch_idx >= m_control_pushed.size()) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) +
                            "(): batch_idx " + std::to_string(batch_idx) +
                            " out of range", GEOPM_ERROR_INVALID,
                            __FILE__, __LINE__);
        }

        m_control_pushed.at(batch_idx)->m_setting = setting;
        m_control_pushed.at(batch_idx)->m_is_adjusted = true;
    }

    // Read the value of a signal immediately, bypassing read_batch().
    // Should not modify m_signal_value
    double LevelZeroIOGroup::read_signal(const std::string &signal_name,
                                         int domain_type, int domain_idx)
    {
        if (!is_valid_signal(signal_name)) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) +
                            ": " + signal_name + " not valid for LevelZeroIOGroup",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        if (domain_type != signal_domain_type(signal_name)) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) + ": "
                            + signal_name + ": domain_type must be " +
                            std::to_string(signal_domain_type(signal_name)),
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        if (domain_idx < 0 ||
            domain_idx >= m_platform_topo.num_domain(signal_domain_type(signal_name))) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) +
                            ": domain_idx out of range.", GEOPM_ERROR_INVALID,
                            __FILE__, __LINE__);
        }
        if (string_ends_with(signal_name, "_TIMESTAMP")) {
            return NAN;
        }

        double result = NAN;
        auto it = m_signal_available.find(signal_name);
        if (it != m_signal_available.end()) {
            if (signal_name.find(":METRIC:") == std::string::npos) {
                // PlatformIO will try and read a METRIC signal in some instances before
                // allowing a push_signal & read batch to occur, so we can't just error
                // on METRIC signals.  We can skip them though.
                result = (it->second.m_signals.at(domain_idx))->read();
            } // else: skip "METRIC" signals for now
        }
        else {
    #ifdef GEOPM_DEBUG
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) +
                            ": Handling not defined for " + signal_name,
                            GEOPM_ERROR_LOGIC, __FILE__, __LINE__);
    #endif
        }
        return result;
    }

    // Write to the control immediately, bypassing write_batch()
    void LevelZeroIOGroup::write_control(const std::string &control_name,
                                         int domain_type, int domain_idx,
                                         double setting)
    {
        if (!is_valid_control(control_name)) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) + ": "
                            + control_name + " not valid for LevelZeroIOGroup",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        if (domain_type != control_domain_type(control_name)) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) + ": "
                            + control_name + ": domain_type must be " +
                            std::to_string(control_domain_type(control_name)),
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        if (domain_idx < 0 ||
            domain_idx >= m_platform_topo.num_domain(
                                          control_domain_type(control_name))) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) +
                            ": domain_idx out of range.", GEOPM_ERROR_INVALID,
                            __FILE__, __LINE__);
        }

        if (control_name == M_NAME_PREFIX + "GPU_CORE_FREQUENCY_MIN_CONTROL" ||
            control_name == "GPU_CORE_FREQUENCY_MIN_CONTROL") {
            double curr_max = read_signal(M_NAME_PREFIX + "GPU_CORE_FREQUENCY_MAX_CONTROL",
                                          domain_type, domain_idx);
            m_levelzero_device_pool.frequency_control(domain_type, domain_idx,
                                                      geopm::LevelZero::M_DOMAIN_COMPUTE,
                                                      setting / 1e6, curr_max / 1e6);
        }
        else if (control_name == M_NAME_PREFIX + "GPU_CORE_FREQUENCY_MAX_CONTROL" ||
                 control_name == "GPU_CORE_FREQUENCY_MAX_CONTROL") {
            double curr_min = read_signal(M_NAME_PREFIX + "GPU_CORE_FREQUENCY_MIN_CONTROL",
                                          domain_type, domain_idx);
            m_levelzero_device_pool.frequency_control(domain_type, domain_idx,
                                                      geopm::LevelZero::M_DOMAIN_COMPUTE,
                                                      curr_min / 1e6, setting / 1e6);
        }
        else if(control_name == M_NAME_PREFIX + "GPU_CORE_PERFORMANCE_FACTOR_CONTROL") {
            m_levelzero_device_pool.performance_factor_control(domain_type, domain_idx,
                                                               geopm::LevelZero::M_DOMAIN_COMPUTE,
                                                               setting * 100);
        }
        else {
    #ifdef GEOPM_DEBUG
                throw Exception("LevelZeroIOGroup::" + std::string(__func__) +
                                "Handling not defined for " + control_name,
                                GEOPM_ERROR_LOGIC, __FILE__, __LINE__);
    #endif
        }
    }

    // Implemented to allow an IOGroup to save platform settings before starting
    // to adjust them
    void LevelZeroIOGroup::save_control(void)
    {
        for (int domain_idx = 0;
             domain_idx < m_platform_topo.num_domain(GEOPM_DOMAIN_GPU_CHIP);
             ++domain_idx) {

            try {
                // Currently only the levelzero compute domain control is supported.
                // As new controls are added they should be included
                m_frequency_range.at(domain_idx) =
                    m_levelzero_device_pool.frequency_range(GEOPM_DOMAIN_GPU_CHIP, domain_idx,
                                                            geopm::LevelZero::M_DOMAIN_COMPUTE);
            }
            catch (const geopm::Exception &ex) {
                throw Exception("LevelZeroIOGroup::" + std::string(__func__) + ": "
                                + " Failed to fetch frequency control range for "
                                " GPU_CHIP domain " + std::to_string(domain_idx) +
                                "due to exception: " + ex.what(),
                                GEOPM_ERROR_INVALID, __FILE__, __LINE__);
            }

            if (m_is_perf_factor_enabled) {
                try {
                    // Currently only the levelzero compute domain control is supported.
                    // As new controls are added they should be included
                    m_perf_factor.at(domain_idx) =
                        m_levelzero_device_pool.performance_factor(GEOPM_DOMAIN_GPU_CHIP,
                                                                   domain_idx,
                                                                   geopm::LevelZero::M_DOMAIN_COMPUTE);
                }
                catch (const geopm::Exception &ex) {
                    throw Exception("LevelZeroIOGroup::" + std::string(__func__) + ": "
                                    + " Failed to fetch performance factor value for "
                                    " GPU_CHIP domain " + std::to_string(domain_idx) +
                                    "due to exception: " + ex.what(),
                                    GEOPM_ERROR_INVALID, __FILE__, __LINE__);
                }
            }
        }
    }

    // Implemented to allow an IOGroup to restore previously saved
    // platform settings
    void LevelZeroIOGroup::restore_control(void)
    {
        for (int domain_idx = 0;
             domain_idx < m_platform_topo.num_domain(GEOPM_DOMAIN_GPU_CHIP);
             ++domain_idx) {
            try {
                // Currently only the levelzero compute domain control is supported.
                // As new controls are added they should be included
                m_levelzero_device_pool.frequency_control(GEOPM_DOMAIN_GPU_CHIP,
                                        domain_idx, geopm::LevelZero::M_DOMAIN_COMPUTE,
                                        m_frequency_range.at(domain_idx).first,
                                        m_frequency_range.at(domain_idx).second);
            }
            catch (const geopm::Exception &ex) {
#ifdef GEOPM_DEBUG
                std::cerr << "Warning: <geopm> LevelZeroIOGroup: Failed to "
                             "restore frequency control settings for "
                             "GPU_CHIP domain " << std::to_string(domain_idx)
                             << ".  Exception: " << ex.what()
                             << std::endl;
#endif
            }
            if (m_is_perf_factor_enabled) {
                try {
                    // Currently only the levelzero compute domain control is supported.
                    // As new controls are added they should be included
                    m_levelzero_device_pool.performance_factor_control(GEOPM_DOMAIN_GPU_CHIP,
                                            domain_idx,
                                            geopm::LevelZero::M_DOMAIN_COMPUTE,
                                            m_perf_factor.at(domain_idx));
                }
                catch (const geopm::Exception &ex) {
#ifdef GEOPM_DEBUG
                    std::cerr << "Warning: <geopm> LevelZeroIOGroup: Failed to "
                                 "restore frequency control settings for "
                                 "GPU_CHIP domain " << std::to_string(domain_idx)
                                 << ".  Exception: " << ex.what()
                                 << std::endl;
#endif
                }
            }
        }
    }

    // Hint to Agent about how to aggregate signals from this IOGroup
    std::function<double(const std::vector<double> &)> LevelZeroIOGroup::agg_function(const std::string &signal_name) const
    {
        auto it = m_signal_available.find(signal_name);
        if (it == m_signal_available.end()) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) + ": "
                            + signal_name + "not valid for LevelZeroIOGroup",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        return it->second.m_agg_function;
    }

    // Specifies how to print signals from this IOGroup
    std::function<std::string(double)> LevelZeroIOGroup::format_function(const std::string &signal_name) const
    {
        auto it = m_signal_available.find(signal_name);
        if (it == m_signal_available.end()) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) + ": "
                            + signal_name + "not valid for LevelZeroIOGroup",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        return it->second.m_format_function;
    }

    // A user-friendly description of each signal
    std::string LevelZeroIOGroup::signal_description(const std::string &signal_name) const
    {
        if (!is_valid_signal(signal_name)) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) +
                            ": signal_name " + signal_name +
                            " not valid for LevelZeroIOGroup.",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }

        signal_info signal = m_signal_available.at(signal_name);

        std::ostringstream oss;
        oss << "    description: " << signal.m_description << "\n"
            << "    units: " << IOGroup::units_to_string(signal.m_units) << "\n"
            << "    aggregation: " << Agg::function_to_name(signal.m_agg_function) << "\n"
            << "    domain: " << platform_topo().domain_type_to_name(signal.m_domain_type) << "\n"
            << "    iogroup: LevelZeroIOGroup";
        return oss.str();
    }

    // A user-friendly description of each control
    std::string LevelZeroIOGroup::control_description(const std::string &control_name) const
    {
        if (!is_valid_control(control_name)) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) + ": " +
                            control_name + "not valid for LevelZeroIOGroup",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        control_info control = m_control_available.at(control_name);

        std::ostringstream oss;
        oss << "    description: " << control.m_description << "\n"
            << "    units: " << IOGroup::units_to_string(control.m_units) << "\n"
            << "    aggregation: " << Agg::function_to_name(control.m_agg_function) << "\n"
            << "    domain: " << platform_topo().domain_type_to_name(control.m_domain_type) << "\n"
            << "    iogroup: LevelZeroIOGroup";
        return oss.str();
    }

    std::string LevelZeroIOGroup::name(void) const
    {
        return plugin_name();
    }

    // Name used for registration with the IOGroup factory
    std::string LevelZeroIOGroup::plugin_name(void)
    {
        return M_PLUGIN_NAME;
    }

    int LevelZeroIOGroup::signal_behavior(const std::string &signal_name) const
    {
        if (!is_valid_signal(signal_name)) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) +
                            ": signal_name " + signal_name +
                            " not valid for LevelZeroIOGroup.",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        return m_signal_available.at(signal_name).behavior;
    }

    // Function used by the factory to create objects of this type
    std::unique_ptr<IOGroup> LevelZeroIOGroup::make_plugin(void)
    {
        return geopm::make_unique<LevelZeroIOGroup>();
    }

    void LevelZeroIOGroup::register_signal_alias(const std::string &alias_name,
                                                 const std::string &signal_name)
    {
        if (m_signal_available.find(alias_name) != m_signal_available.end()) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) +
                            ": signal_name " + alias_name +
                            " was previously registered.",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        auto it = m_signal_available.find(signal_name);
        if (it == m_signal_available.end()) {
            // skip adding an alias if underlying signal is not found
            return;
        }

        // copy signal info but append to description
        m_signal_available[alias_name] = it->second;
        m_signal_available[alias_name].m_description =
            m_signal_available[signal_name].m_description +
            "\n    alias_for: " + signal_name;

        auto der_it = m_derivative_signal_map.find(signal_name);
        if (der_it != m_derivative_signal_map.end()) {
            m_derivative_signal_map[alias_name] = der_it->second;
        }
    }

    void LevelZeroIOGroup::register_control_alias(const std::string &alias_name,
                                                  const std::string &control_name)
    {
        if (m_control_available.find(alias_name) != m_control_available.end()) {
            throw Exception("LevelZeroIOGroup::" + std::string(__func__) +
                            ": control_name " + alias_name +
                            " was previously registered.",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        auto it = m_control_available.find(control_name);
        if (it == m_control_available.end()) {
            // skip adding an alias if underlying control is not found
            return;
        }
        // copy control info but append to description
        m_control_available[alias_name] = it->second;
        m_control_available[alias_name].m_description =
            m_control_available[control_name].m_description +
            "\n    alias_for: " + control_name;
    }

    void LevelZeroIOGroup::save_control(const std::string &save_path)
    {
        std::shared_ptr<SaveControl> save_ctl = m_mock_save_ctl;
        if (save_ctl == nullptr) {
            save_ctl = SaveControl::make_unique(*this);
        }
        save_ctl->write_json(save_path);
    }

    void LevelZeroIOGroup::restore_control(const std::string &save_path)
    {
        std::shared_ptr<SaveControl> save_ctl = m_mock_save_ctl;
        if (save_ctl == nullptr) {
            save_ctl = SaveControl::make_unique(geopm::read_file(save_path));
        }
        save_ctl->restore(*this);
    }

}
