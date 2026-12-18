/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */


#include "SysfsIOGroup.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <set>
#include <sstream>
#include <string>

#include "geopm/Agg.hpp"
#include "geopm/Exception.hpp"
#include "geopm/Helper.hpp"
#include "geopm/IOGroup.hpp"
#include "geopm/PlatformTopo.hpp"
#include "geopm/SaveControl.hpp"

#include "IOUring.hpp"
#include "TimeSignal.hpp"
#include "DerivativeSignal.hpp"

using geopm::Exception;
using geopm::PlatformTopo;

namespace geopm
{
    class LambdaSignal : public Signal
    {
        public:
            LambdaSignal(std::function<double(void)> sample_fn,
                         std::function<double(void)> read_fn)
                : m_sample_fn(std::move(sample_fn))
                , m_read_fn(std::move(read_fn))
            {
            }
            void setup_batch(void) override {}
            double sample(void) override
            {
                return m_sample_fn();
            }
            [[nodiscard]] double read(void) const override
            {
                return m_read_fn();
            }
        private:
            std::function<double(void)> m_sample_fn;
            std::function<double(void)> m_read_fn;
    };
    static const std::string CPUFREQ_DIRECTORY = "/sys/devices/system/cpu/cpufreq";

    // Open a cpufreq attribute file for a given cpufreq resource. Return the opened fd.
    static UniqueFd open_resource_attribute(const std::string& path, bool do_write)
    {
        UniqueFd fd = open(path.c_str(), do_write ? O_WRONLY : O_RDONLY);
        if (fd.get() == -1) {
            throw geopm::Exception("open_resource_attribute() failed to open " + path,
                                   errno, __FILE__, __LINE__);
        }
        return fd;
    }

    // Read a double from a cpufreq resource's opened sysfs attribute file.
    static std::string read_resource_attribute_fd(int fd)
    {
        char buf[SysfsDriver::M_IO_BUFFER_SIZE] = {0};
        const int read_bytes = read(fd, buf, sizeof buf - 1);
        if (read_bytes < 0) {
            throw geopm::Exception("SysfsIOGroup failed to read signal",
                                   errno, __FILE__, __LINE__);
        }
        if (static_cast<size_t>(read_bytes) >= sizeof buf) {
            throw geopm::Exception("SysfsIOGroup truncated read signal",
                                   GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        buf[read_bytes] = '\0';

        return std::string(buf);
    }

    // Write a double to a cpufreq resource's opened sysfs attribute file.
    static void write_resource_attribute_fd(int fd, const std::string &value)
    {
        const int write_bytes = pwrite(fd, value.c_str(), value.length() + 1, 0);
        if (write_bytes < 0) {
            throw geopm::Exception("SysfsIOGroup failed to write control, value: " + value,
                                   errno, __FILE__, __LINE__);
        }
        if (static_cast<size_t>(write_bytes) < value.length() + 1) {
            throw geopm::Exception("SysfsIOGroup truncated write control",
                                   GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
    }

    // Return true if this process has read access to the given path
    static bool do_have_read_access(const std::string &path)
    {
        return access(path.c_str(), R_OK) == 0;
    }

    // Return true if this process has write access to the given path
    static bool do_have_write_access(const std::string &path)
    {
        return access(path.c_str(), R_OK|W_OK) == 0;
    }

    SysfsIOGroup::SysfsIOGroup(std::shared_ptr<SysfsDriver> driver)
        : SysfsIOGroup(std::move(driver), platform_topo(), nullptr, nullptr, nullptr)
    {
    }

    // Set up mapping between signal and control names and corresponding indices
    SysfsIOGroup::SysfsIOGroup(std::shared_ptr<SysfsDriver> driver,
                               const PlatformTopo &topo,
                               std::shared_ptr<SaveControl> control_saver,
                               std::shared_ptr<IOUring> batch_reader,
                               std::shared_ptr<IOUring> batch_writer)
        : m_driver(std::move(driver))
        , m_platform_topo(topo)
        , m_do_batch_read(false)
        , m_do_batch_write(false)
        , m_is_batch_read(false)
        , m_is_batch_write(false)
        , m_control_value{}
        , m_properties(m_driver->properties())
        , m_derived_signals(m_driver->derived_signals())
        , m_time_zero(std::make_shared<geopm_time_s>(time_zero()))
        , m_time_batch(std::make_shared<double>(NAN))
        , m_time_signal(std::make_shared<TimeSignal>(m_time_zero, m_time_batch))
        , m_derivative_window(8)
        , m_sleep_time(0.005)
        , m_pushed_info_signal{}
        , m_pushed_info_control{}
        , m_control_saver(std::move(control_saver))
        , m_batch_reader(std::move(batch_reader))
        , m_batch_writer(std::move(batch_writer))
    {
        for (const auto &it : m_properties) {
            m_signals.try_emplace(it.first, std::cref(it.second));
            if (it.second.is_writable) {
                m_controls.try_emplace(it.first, std::cref(it.second));
            }
        }
        // Check that all of the attributes are populated in sysfs
        for (const auto &sig_it : signal_names()) {
            const auto prop_it = m_properties.find(sig_it);
            if (prop_it != m_properties.end() && prop_it->second.alias != "") {
                m_signals.try_emplace(prop_it->second.alias, std::cref(prop_it->second));
            }
        }
        for (const auto &con_it : control_names()) {
            const auto &prop_it = m_properties.find(con_it);
            if (prop_it != m_properties.end() && prop_it->second.alias != "") {
                m_controls.try_emplace(prop_it->second.alias, std::cref(prop_it->second));
            }
        }
    }

    SysfsIOGroup::~SysfsIOGroup()
    {
    }

    // Extract the set of all signal names from the index map
    std::set<std::string> SysfsIOGroup::signal_names(void) const
    {
        std::set<std::string> result;
        for (const auto &it : m_signals) {
            std::string attribute_path;
            try {
                attribute_path = m_driver->attribute_path(it.second.get().name, 0);
            }
            catch (const Exception &e) {
                continue;
            }
            if (do_have_read_access(attribute_path)) {
                result.insert(it.first);
            }
        }
        for (const auto &it : m_derived_signals) {
            if (is_valid_signal_domain(it.first, 0)) {
                result.insert(it.first);
            }
        }
        return result;
    }

    // Extract the set of all control names from the index map
    std::set<std::string> SysfsIOGroup::control_names(void) const
    {
        std::set<std::string> result;
        for (const auto &it : m_controls) {
            std::string attribute_path;
            try {
                attribute_path = m_driver->attribute_path(it.second.get().name, 0);
            }
            catch (const Exception &e) {
                continue;
            }
            if (do_have_write_access(attribute_path)) {
                result.insert(it.first);
            }
        }
        return result;
    }

    bool SysfsIOGroup::is_valid_signal(const std::string &signal_name) const
    {
        return is_valid_signal_domain(signal_name, 0);
    }

    bool SysfsIOGroup::is_valid_signal_domain(const std::string &signal_name, int domain_idx) const
    {
        bool result = false;
        const SysfsDriver::properties_s *property = nullptr;
        auto derived_it = m_derived_signals.find(signal_name);
        if (derived_it != m_derived_signals.end()) {
            const auto &source_name = derived_it->second.source_signal;
            auto source_it = m_signals.find(source_name);
            if (source_it != m_signals.end()) {
                property = &source_it->second.get();
            }
        }
        else {
            auto it = m_signals.find(signal_name);
            if (it != m_signals.end()) {
                property = &it->second.get();
            }
        }

        if (property != nullptr) {
            // The IOGroup is aware of this signal. But is the signal readable right now?
            try {
                result = do_have_read_access(m_driver->attribute_path(property->name, domain_idx));
            }
            catch (const Exception &e) {

            }
        }
        return result;
    }

    bool SysfsIOGroup::is_valid_control(const std::string &control_name) const
    {
        return is_valid_control_domain(control_name, 0);
    }

    bool SysfsIOGroup::is_valid_control_domain(const std::string &control_name, int domain_idx) const
    {
        bool result = false;
        auto it = m_controls.find(control_name);
        if (it != m_controls.end()) {
            // The IOGroup is aware of this control. But is the control writable right now?
            try {
                result = do_have_write_access(m_driver->attribute_path(it->second.get().name, domain_idx));
            }
            catch (const Exception &e) {

            }
        }
        return result;
    }

    // Return domain for all valid signals
    int SysfsIOGroup::signal_domain_type(const std::string &signal_name) const
    {
        int result = GEOPM_DOMAIN_INVALID;
        auto derived_it = m_derived_signals.find(signal_name);
        if (derived_it != m_derived_signals.end()) {
            const auto &source_name = derived_it->second.source_signal;
            result = m_driver->domain_type(source_name);
        }
        else {
            const auto it = m_signals.find(signal_name);
            if (it != m_signals.end()) {
                result = m_driver->domain_type(it->second.get().name);
            }
        }
        return result;
    }

    // Return domain for all valid controls
    int SysfsIOGroup::control_domain_type(const std::string &control_name) const
    {
        int result = GEOPM_DOMAIN_INVALID;
        const auto it = m_controls.find(control_name);
        if (it != m_controls.end()) {
            result = m_driver->domain_type(it->second.get().name);
        }
        return result;
    }

    int SysfsIOGroup::push_driver_signal(const std::string &signal_name, int domain_type, int domain_idx)
    {
        const std::string cname = check_request(__func__, signal_name, "", domain_type, domain_idx);
        auto pushed_it = std::find_if(m_pushed_info_signal.begin(),
                                      m_pushed_info_signal.end(),
        [signal_name, domain_idx](const m_pushed_info_s &info) {
            return !info.is_derived_signal &&
                   info.name == signal_name &&
                   info.domain_idx == domain_idx;
        });
        int signal_idx = -1;
        if (pushed_it != m_pushed_info_signal.end()) {
            // This has already been pushed. Return the same index as before.
            signal_idx = std::distance(m_pushed_info_signal.begin(), pushed_it);
        }
        else {
            auto path = m_driver->attribute_path(cname, domain_idx);
            UniqueFd fd = open_resource_attribute(path, false);

            m_pushed_info_signal.push_back(m_pushed_info_s {
                    std::move(fd),
                    signal_name,
                    domain_type,
                    domain_idx,
                    NAN,
                    false,
                    std::make_shared<int>(0),
                    {},
                    m_driver->signal_parse(cname),
                    m_driver->control_gen(cname),
                    true,
                    false,
                    -1,
                    nullptr
                });

            m_do_batch_read = true;
            signal_idx = m_pushed_info_signal.size() - 1;
        }

        return signal_idx;
    }

    int SysfsIOGroup::push_derived_signal(const std::string &signal_name,
                                          const SysfsDriver::derived_signal_info_s &info,
                                          int domain_type,
                                          int domain_idx)
    {
        const std::string source_request = info.source_alias.empty() ? info.source_signal
                                                               : info.source_alias;
        const int source_idx = push_driver_signal(source_request, domain_type, domain_idx);
        auto pushed_it = std::find_if(m_pushed_info_signal.begin(),
                                      m_pushed_info_signal.end(),
        [signal_name, domain_idx](const m_pushed_info_s &entry) {
            return entry.is_derived_signal &&
                   entry.name == signal_name &&
                   entry.domain_idx == domain_idx;
        });

        int signal_idx = -1;
        if (pushed_it != m_pushed_info_signal.end()) {
            signal_idx = std::distance(m_pushed_info_signal.begin(), pushed_it);
        }
        else {
            auto energy_sample_fn = [this, source_idx]() {
                return signal_value_by_index(source_idx);
            };
            auto energy_read_fn = [this, info, domain_idx]() {
                return read_driver_signal(info.source_signal, domain_idx);
            };
            auto energy_signal = std::make_shared<LambdaSignal>(energy_sample_fn, energy_read_fn);
            m_time_signal->setup_batch();
            auto derivative_signal =
                std::make_shared<DerivativeSignal>(m_time_signal, energy_signal,
                                                   m_derivative_window, m_sleep_time);
            derivative_signal->setup_batch();

            m_pushed_info_signal.push_back(m_pushed_info_s {
                    UniqueFd(-1),
                    signal_name,
                    domain_type,
                    domain_idx,
                    NAN,
                    false,
                    std::make_shared<int>(0),
                    {},
                    nullptr,
                    nullptr,
                    false,
                    true,
                    source_idx,
                    derivative_signal
                });

            signal_idx = m_pushed_info_signal.size() - 1;
        }

        return signal_idx;
    }

    double SysfsIOGroup::signal_value_by_index(int idx) const
    {
        if (idx < 0 || static_cast<size_t>(idx) >= m_pushed_info_signal.size()) {
            throw Exception("SysfsIOGroup::signal_value_by_index(): index out of range.",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        return m_pushed_info_signal[idx].value;
    }

    // Mark the given signal to be read by read_batch()
    int SysfsIOGroup::push_signal(const std::string &signal_name, int domain_type, int domain_idx)
    {
        if (m_is_batch_read) {
            throw Exception("SysfsIOGroup::push_signal(): cannot push signal after call to read_batch().",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        int signal_idx = -1;
        auto derived_it = m_derived_signals.find(signal_name);
        if (derived_it != m_derived_signals.end()) {
            signal_idx = push_derived_signal(signal_name, derived_it->second, domain_type, domain_idx);
        }
        else {
            signal_idx = push_driver_signal(signal_name, domain_type, domain_idx);
        }

        return signal_idx;
    }

    // Mark the given control to be written by write_batch()
    int SysfsIOGroup::push_control(const std::string &control_name, int domain_type, int domain_idx)
    {
        if (m_is_batch_write) {
            throw Exception("SysfsIOGroup::push_control(): Cannot push control " + control_name +
                            "because batch writes have already been triggered.",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        const std::string cname = check_request(__func__, "", control_name, domain_type, domain_idx);
        auto pushed_it = std::find_if(m_pushed_info_control.begin(),
                                      m_pushed_info_control.end(),
        [control_name, domain_idx](const m_pushed_info_s &info) {
            return info.name == control_name && info.domain_idx == domain_idx;
        });
        int control_idx = -1;

        if (pushed_it != m_pushed_info_control.end()) {
            // This has already been pushed. Return the same index as before.
            control_idx = std::distance(m_pushed_info_control.begin(), pushed_it);
        }
        else {
            auto path = m_driver->attribute_path(cname, domain_idx);
            UniqueFd fd = open_resource_attribute(path, true);

            // This is a newly-pushed control. Give it a new index.
            m_pushed_info_control.push_back(m_pushed_info_s {
                    std::move(fd),
                    control_name,
                    domain_type,
                    domain_idx,
                    NAN,
                    false,
                    std::make_shared<int>(0),
                    {},
                    m_driver->signal_parse(cname),
                    m_driver->control_gen(cname),
                    true,
                    false,
                    -1,
                    nullptr
                });
            control_idx = m_pushed_info_control.size() - 1;
        }

        m_do_batch_write = true;
        return control_idx;
    }

    void SysfsIOGroup::read_batch(void)
    {
        m_is_batch_read = true;
        if (m_do_batch_read) {
            if (!m_batch_reader) {
                m_batch_reader = IOUring::make_unique(m_pushed_info_signal.size());
            }
            try {
                for (auto &info : m_pushed_info_signal) {
                    if (!info.is_driver_signal) {
                        continue;
                    }
                    m_batch_reader->prep_read(
                        info.last_io_return, info.fd.get(), info.buf.data(), info.buf.size(), 0);
                }
                m_batch_reader->submit();
            }
            catch (...) {
                // Drop the batch IO object so unsubmitted operations are never run
                m_batch_reader.reset();
                throw;
            }
            for (auto &info : m_pushed_info_signal) {
                if (!info.is_driver_signal) {
                    continue;
                }
                if (*info.last_io_return < 0) {
                    throw geopm::Exception("SysfsIOGroup failed to read signal",
                                           errno, __FILE__, __LINE__);
                }
                const size_t bytes_read = static_cast<size_t>(*info.last_io_return);
                if (bytes_read >= info.buf.size()) {
                    throw geopm::Exception("SysfsIOGroup truncated read signal",
                                           GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
                }
                info.buf[bytes_read] = '\0';

                info.value = info.parse(std::string(info.buf.data()));
            }
        }
        *m_time_batch = geopm_time_since(m_time_zero.get());
        for (auto &info : m_pushed_info_signal) {
            if (info.is_derived_signal && info.signal) {
                info.value = info.signal->sample();
            }
        }
    }

    void SysfsIOGroup::write_batch(void)
    {
        if (write_batch_retry(false)) {
            write_batch_retry(true);
        }
    }

    bool SysfsIOGroup::write_batch_retry(bool isRetry)
    {
        // Return true if a retry should be made
        bool result = false;
        int last_errno = 0;
        std::vector<std::string> failed_names;

        m_is_batch_write = true;
        if (m_do_batch_write) {
            if (!m_batch_writer) {
                m_batch_writer = IOUring::make_unique(m_pushed_info_control.size());
            }

            try {
                for (auto &info : m_pushed_info_control) {
                    if (info.do_write && !std::isnan(info.value)) {
                        const std::string setting = info.gen(info.value);
                        if (setting.length() >= info.buf.size()) {
                            throw geopm::Exception("SysfsIOGroup control value is too long",
                                                   GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
                        }
                        std::memcpy(info.buf.data(), setting.c_str(), setting.length() + 1);
                        m_batch_writer->prep_write(
                            info.last_io_return, info.fd.get(), info.buf.data(),
                            static_cast<unsigned>(setting.length() + 1), 0);
                    }
                }
                m_batch_writer->submit();
            }
            catch (...) {
                // Drop the batch IO object so unsubmitted operations are never run
                m_batch_writer.reset();
                throw;
            }
            for (auto &info : m_pushed_info_control) {
                if (info.do_write && !std::isnan(info.value)) {
                    if (*info.last_io_return < 0) {
                        failed_names.push_back(info.name);
                        last_errno = errno;
                        result = true;
                    }
                    else {
                        info.do_write = false;
                    }
                }
            }
        }
        if (result && isRetry) {
            throw geopm::Exception("SysfsIOGroup failed to write controls: \"" +
                                   geopm::string_join(failed_names, "\", \"") + "\"",
                                   last_errno, __FILE__, __LINE__);
        }
        return result;
    }

    double SysfsIOGroup::sample(int batch_idx)
    {
        if (batch_idx < 0 || static_cast<size_t>(batch_idx) >= m_pushed_info_signal.size()) {
            throw Exception("SysfsIOGroup::sample(): batch_idx out of range.",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        if (!m_is_batch_read) {
            throw Exception("SysfsIOGroup::sample(): signal has not been read.",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        return m_pushed_info_signal[static_cast<size_t>(batch_idx)].value;
    }

    // Save a setting to be written by a future write_batch()
    void SysfsIOGroup::adjust(int batch_idx, double setting)
    {
        if (batch_idx < 0 || static_cast<size_t>(batch_idx) >= m_pushed_info_control.size()) {
            throw Exception("SysfsIOGroup::adjust(): batch_idx out of range.",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        auto &info = m_pushed_info_control[static_cast<size_t>(batch_idx)];
        if (info.value != setting) {
            info.do_write = true;
            info.value = setting;
        }
    }

    double SysfsIOGroup::read_signal(const std::string &signal_name, int domain_type, int domain_idx)
    {
        const std::string cname = check_request(__func__, signal_name, "", domain_type, domain_idx);
        double result = NAN;
        auto derived_it = m_derived_signals.find(cname);
        if (derived_it != m_derived_signals.end()) {
            result = read_derived_signal(derived_it->second, domain_type, domain_idx);
        }
        else {
            result = read_driver_signal(cname, domain_idx);
        }
        return result;
    }

    double SysfsIOGroup::read_driver_signal(const std::string &canonical_name, int domain_idx) const
    {
        UniqueFd fd = open_resource_attribute(m_driver->attribute_path(canonical_name, domain_idx), false);
        const double read_value = m_driver->signal_parse(canonical_name)(read_resource_attribute_fd(fd.get()));
        return read_value;
    }

    double SysfsIOGroup::read_derived_signal(const SysfsDriver::derived_signal_info_s &info,
                                             int domain_type,
                                             int domain_idx)
    {
        (void)domain_type;
        auto local_time_zero = std::make_shared<geopm_time_s>(time_zero());
        auto local_time_batch = std::make_shared<double>(NAN);
        auto time_signal = std::make_shared<TimeSignal>(local_time_zero, local_time_batch);
        time_signal->setup_batch();
        auto energy_fn = [this, info, domain_idx]() {
            return read_driver_signal(info.source_signal, domain_idx);
        };
        auto energy_signal = std::make_shared<LambdaSignal>(energy_fn, energy_fn);
        const DerivativeSignal derivative(time_signal, energy_signal, m_derivative_window, m_sleep_time);
        return derivative.read();
    }

    // Write to the control immediately, bypassing write_batch()
    void SysfsIOGroup::write_control(const std::string &control_name, int domain_type, int domain_idx, double setting)
    {
        const std::string cname = check_request(__func__, "", control_name, domain_type, domain_idx);
        UniqueFd fd = open_resource_attribute(m_driver->attribute_path(cname, domain_idx), true);
        write_resource_attribute_fd(fd.get(), m_driver->control_gen(cname)(setting));
    }

    void SysfsIOGroup::save_control(void)
    {
        auto cnames = control_names();
        if (!cnames.empty() && m_control_saver == nullptr) {
            m_control_saver = SaveControl::make_unique(*this);
            m_unsaved_controls = m_control_saver->unsaved_controls(cnames);
        }
    }

    void SysfsIOGroup::save_control(const std::string &save_path)
    {
        auto cnames = control_names();
        if (!cnames.empty()) {
            if (m_control_saver == nullptr) {
                m_control_saver = SaveControl::make_unique(*this);
                m_unsaved_controls = m_control_saver->unsaved_controls(cnames);
            }
            m_control_saver->write_json(save_path);
        }
    }

    void SysfsIOGroup::restore_control(void)
    {
        if (m_control_saver != nullptr) {
            m_control_saver->restore(*this);
        }
    }

    void SysfsIOGroup::restore_control(const std::string &save_path)
    {
        auto cnames = control_names();
        if (!cnames.empty() && m_control_saver == nullptr) {
            m_control_saver = SaveControl::make_unique(geopm::read_file(save_path));
            m_unsaved_controls = m_control_saver->unsaved_controls(cnames);
        }
        if (m_control_saver != nullptr) {
            m_control_saver->restore(*this);
        }
    }

    std::function<double(const std::vector<double> &)> SysfsIOGroup::agg_function(
        const std::string &signal_name) const
    {
        if (!is_valid_signal(signal_name)) {
            throw Exception("SysfsIOGroup:agg_function(): " + signal_name +
                            "not valid for SysfsIOGroup",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        std::function<double(const std::vector<double> &)> result;
        auto derived_it = m_derived_signals.find(signal_name);
        if (derived_it != m_derived_signals.end()) {
            result = derived_it->second.properties.aggregation_function;
        }
        else {
            const auto &property = m_signals.at(signal_name);
            result = property.get().aggregation_function;
        }

        return result;
    }

    std::function<std::string(double)> SysfsIOGroup::format_function(const std::string &signal_name) const
    {
        if (!is_valid_signal(signal_name)) {
            throw Exception("SysfsIOGroup::format_function(): " + signal_name +
                            "not valid for TimeIOGroup",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        std::function<std::string(double)> result;
        auto derived_it = m_derived_signals.find(signal_name);
        if (derived_it != m_derived_signals.end()) {
            result = derived_it->second.properties.format_function;
        }
        else {
            const auto &property = m_signals.at(signal_name);
            result = property.get().format_function;
        }

        return result;
    }

    // A user-friendly description of each signal
    std::string SysfsIOGroup::signal_description(const std::string &signal_name) const
    {
        if (!is_valid_signal(signal_name)) {
            throw Exception("SysfsIOGroup::signal_description(): signal_name " + signal_name +
                            " not valid for SysfsIOGroup.",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        const SysfsDriver::properties_s *property = nullptr;
        auto derived_it = m_derived_signals.find(signal_name);
        if (derived_it != m_derived_signals.end()) {
            property = &derived_it->second.properties;
        }
        else {
            property = &m_signals.at(signal_name).get();
        }
        std::ostringstream result;
        const std::string cname = canonical_name(signal_name);
        result << "    description: " << property->description << "\n"
               << ((signal_name != cname) ? "    alias_for: " + cname + "\n" : "")
               << "    units: " << IOGroup::units_to_string(property->units) << '\n'
               << "    aggregation: " << geopm::Agg::function_to_name(property->aggregation_function) << '\n'
               << "    domain: " << m_platform_topo.domain_type_to_name(m_driver->domain_type(cname)) << '\n'
               << "    iogroup: " << m_driver->driver();

        return result.str();
    }

    std::string SysfsIOGroup::control_description(const std::string &control_name) const
    {
        if (!is_valid_control(control_name)) {
            throw Exception("SysfsIOGroup::control_description(): " + control_name +
                            "not valid for SysfsIOGroup",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        return signal_description(control_name);
    }

    int SysfsIOGroup::signal_behavior(const std::string &signal_name) const
    {
        if (!is_valid_signal(signal_name)) {
            throw Exception("SysfsIOGroup::signal_behavior(): signal_name " + signal_name +
                            " not valid for SysfsIOGroup.",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        int result = 0;
        auto derived_it = m_derived_signals.find(signal_name);
        if (derived_it != m_derived_signals.end()) {
            result = derived_it->second.properties.behavior;
        }
        else {
            const auto &info = m_signals.at(signal_name);
            result = info.get().behavior;
        }

        return result;
    }

    std::string SysfsIOGroup::name(void) const
    {
        return m_driver->driver();
    }

    std::string SysfsIOGroup::canonical_name(const std::string &name) const
    {
        /// Note: all controls are also signals
        auto derived_it = m_derived_signals.find(name);
        std::string result;
        if (derived_it != m_derived_signals.end()) {
            result = derived_it->second.properties.name;
        }
        else {
            result = m_signals.at(name).get().name;
        }
        return result;
    }

    std::string SysfsIOGroup::check_request(const std::string &method_name,
                                            const std::string &signal_name,
                                            const std::string &control_name,
                                            int domain_type,
                                            int domain_idx) const
    {
        std::string cname;
        if (signal_name != "") {
            cname = signal_name;
            if (!is_valid_signal_domain(signal_name, domain_idx)) {
                throw Exception("SysfsIOGroup::" + method_name + "(): \"" + signal_name +
                                "\"not valid for ",
                                GEOPM_ERROR_INVALID, __FILE__, __LINE__);
            }
        }
        else {
            cname = control_name;
            if (!is_valid_control_domain(control_name, domain_idx)) {
                throw Exception("SysfsIOGroup::" + method_name + "(): \"" + control_name +
                                "\" not valid for " + name(),
                                GEOPM_ERROR_INVALID, __FILE__, __LINE__);
            }
        }
        cname = canonical_name(cname);
        if (domain_type != m_driver->domain_type(cname)) {
            throw Exception("SysfsIOGroup::" + method_name + "(): domain_type must be " +
                            m_platform_topo.domain_type_to_name(m_driver->domain_type(cname)) + ".",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        if (domain_idx < 0 || domain_idx >= m_platform_topo.num_domain(domain_type)) {
            throw Exception("SysfsIOGroup::" + method_name + "(): domain_idx out of range.",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        if ((method_name == "write_control" || method_name == "push_control") &&
            m_unsaved_controls.count(cname) != 0) {
            throw Exception("SysfsIOGroup::" + method_name + "(): Cannot write control setting which could not be read.",
                            GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        return cname;
    }
}
