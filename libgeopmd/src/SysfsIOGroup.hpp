/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef SYSFSIOGROUP_HPP_INCLUDE
#define SYSFSIOGROUP_HPP_INCLUDE

#include <functional>
#include <memory>

#include "geopm/IOGroup.hpp"
#include "geopm/PlatformTopo.hpp"

#include "SysfsDriver.hpp"
#include "Signal.hpp"
#include "UniqueFd.hpp"
#include "geopm_time.h"

namespace geopm
{

    class SaveControl;
    class IOUring;

    class SysfsIOGroup : public IOGroup
    {
        public:
            SysfsIOGroup() = delete;
            SysfsIOGroup(std::shared_ptr<SysfsDriver> driver);
            SysfsIOGroup(std::shared_ptr<SysfsDriver> driver,
                         const PlatformTopo &topo,
                         std::shared_ptr<SaveControl> control_saver,
                         std::shared_ptr<IOUring> batch_reader,
                         std::shared_ptr<IOUring> batch_writer);
            virtual ~SysfsIOGroup();
            std::set<std::string> signal_names(void) const override;
            std::set<std::string> control_names(void) const override;
            bool is_valid_signal(const std::string &signal_name) const override;
            bool is_valid_signal_domain(const std::string &signal_name, int domain_idx) const;
            bool is_valid_control(const std::string &control_name) const override;
            bool is_valid_control_domain(const std::string &control_name, int domain_idx) const;
            int signal_domain_type(const std::string &signal_name) const override;
            int control_domain_type(const std::string &control_name) const override;
            int push_signal(const std::string &signal_name, int domain_type, int domain_idx)  override;
            int push_control(const std::string &control_name, int domain_type, int domain_idx) override;
            void read_batch(void) override;
            void write_batch(void) override;
            double sample(int batch_idx) override;
            void adjust(int batch_idx, double setting) override;
            double read_signal(const std::string &signal_name, int domain_type, int domain_idx) override;
            void write_control(const std::string &control_name, int domain_type, int domain_idx, double setting) override;
            void save_control(void) override;
            void save_control(const std::string &save_path) override;
            void restore_control(void) override;
            void restore_control(const std::string &save_path) override;
            std::function<double(const std::vector<double> &)> agg_function(const std::string &signal_name) const override;
            std::function<std::string(double)> format_function(const std::string &signal_name) const override;
            std::string signal_description(const std::string &signal_name) const override;
            std::string control_description(const std::string &control_name) const override;
            int signal_behavior(const std::string &signal_name) const override;
            std::string name(void) const override;
        private:
            std::string canonical_name(const std::string &name) const;
            std::string check_request(const std::string &method_name,
                                      const std::string &signal_name,
                                      const std::string &control_name,
                                      int domain_type,
                                      int domain_idx) const;
            int push_driver_signal(const std::string &signal_name, int domain_type, int domain_idx);
            int push_derived_signal(const std::string &signal_name,
                                    const SysfsDriver::derived_signal_info_s &info,
                                    int domain_type,
                                    int domain_idx);
            double read_driver_signal(const std::string &canonical_name, int domain_idx) const;
            double read_derived_signal(const SysfsDriver::derived_signal_info_s &info,
                                       int domain_type,
                                       int domain_idx);
            double signal_value_by_index(int idx) const;
            bool write_batch_retry(bool isRetry);
            std::shared_ptr<SysfsDriver> m_driver;
            const geopm::PlatformTopo &m_platform_topo;
            /// Whether any signal has been pushed
            bool m_do_batch_read;
            bool m_do_batch_write;
            /// Whether read_batch() has been called at least once
            bool m_is_batch_read;
            bool m_is_batch_write;
            std::vector<double> m_control_value;
            const std::map<std::string, SysfsDriver::properties_s> m_properties;
            std::map<std::string, std::reference_wrapper<const SysfsDriver::properties_s> > m_signals;
            std::map<std::string, std::reference_wrapper<const SysfsDriver::properties_s> > m_controls;
            const std::map<std::string, SysfsDriver::derived_signal_info_s> m_derived_signals;
            std::shared_ptr<geopm_time_s> m_time_zero;
            std::shared_ptr<double> m_time_batch;
            std::shared_ptr<Signal> m_time_signal;
            int m_derivative_window;
            double m_sleep_time;

            // Information about a single pushed signal or control
            struct m_pushed_info_s {
                UniqueFd fd;
                std::string name;
                int domain_type;
                int domain_idx;
                double value;
                bool do_write;
                std::shared_ptr<int> last_io_return;
                std::array<char, SysfsDriver::M_IO_BUFFER_SIZE> buf;
                std::function<double(const std::string&)> parse;
                std::function<std::string(double)> gen;
                bool is_driver_signal;
                bool is_derived_signal;
                int backing_signal_idx;
                std::shared_ptr<Signal> signal;
            };

            // Pushed signals
            std::vector<m_pushed_info_s> m_pushed_info_signal;
            std::vector<m_pushed_info_s> m_pushed_info_control;
            std::shared_ptr<SaveControl> m_mock_save_ctl;
            std::shared_ptr<SaveControl> m_control_saver;
            std::shared_ptr<IOUring> m_batch_reader;
            std::shared_ptr<IOUring> m_batch_writer;
            std::set<std::string> m_unsaved_controls;
    };

}

#endif
