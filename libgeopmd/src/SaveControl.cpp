/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */


#include "geopm/SaveControl.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "geopm/json11.hpp"
#include "geopm/Helper.hpp"
#include "geopm/Exception.hpp"
#include "geopm/IOGroup.hpp"
#include "geopm/PlatformTopo.hpp"
#include "geopm_topo.h"

using json11::Json;

namespace geopm
{
    static bool is_json_int_in_range(const Json &value, int min_value, int max_value)
    {
        const double number = value.number_value();
        return value.is_number() &&
               number >= min_value && number <= max_value &&
               number == std::floor(number);
    }

    std::unique_ptr<SaveControl>
    SaveControl::make_unique(const std::vector<m_setting_s> &settings)
    {
        return geopm::make_unique<SaveControlImp>(settings);
    }

    std::unique_ptr<SaveControl>
    SaveControl::make_unique(const std::string &json_string)
    {
        return geopm::make_unique<SaveControlImp>(json_string);
    }

    std::unique_ptr<SaveControl>
    SaveControl::make_unique(IOGroup &io_group)
    {
        return geopm::make_unique<SaveControlImp>(io_group, platform_topo());
    }

    SaveControlImp::SaveControlImp(const std::vector<m_setting_s> &settings)
        : m_settings(settings)
        , m_json(json(settings))
    {

    }

    SaveControlImp::SaveControlImp(const std::string &json_string)
        : m_settings(settings(json_string))
        , m_json(json_string)
    {

    }

    SaveControlImp::SaveControlImp(IOGroup &io_group, const PlatformTopo &topo)
        : m_settings(settings(io_group, topo))
        , m_json(json(m_settings))
    {

    }

    std::string SaveControlImp::json(void) const
    {
        return m_json;
    }

    std::vector<SaveControl::m_setting_s> SaveControlImp::settings(void) const
    {
        return m_settings;
    }


    std::string SaveControlImp::json(const std::vector<m_setting_s> &settings)
    {
        std::vector<std::map<std::string, Json> > json_settings;
        for (const auto &ss : settings) {
            if (std::isfinite(ss.setting)) {
                json_settings.push_back({{"name", ss.name},
                                         {"domain_type", ss.domain_type},
                                         {"domain_idx", ss.domain_idx},
                                         {"setting", ss.setting}});
            }
        }
        const Json json_obj(json_settings);
        return json_obj.dump();
    }

    std::vector<SaveControl::m_setting_s>
    SaveControlImp::settings(const std::string &json_string)
    {
        std::vector<m_setting_s> result;
        std::string err;
        const Json root = Json::parse(json_string, err);
        if (!err.empty() || !root.is_array()) {
            throw Exception("SaveControlImp::settings(): Expected a JSON array, unable to parse: " + err,
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        for (const auto &jss : root.array_items()) {
            if (!jss.is_object()) {
                throw Exception("SaveControlImp::settings(): Expected a JSON object, unable to parse",
                                GEOPM_ERROR_INVALID, __FILE__, __LINE__);
            }
            const auto &jss_map = jss.object_items();
            const std::vector<std::string> required_keys = {"name",
                                                            "domain_type",
                                                            "domain_idx",
                                                            "setting"};
            if (jss_map.size() != required_keys.size()) {
                throw Exception("SaveControlImp::Settings(): JSON object representing m_setting_s must have four fields",
                                GEOPM_ERROR_INVALID, __FILE__, __LINE__);
            }
            for (const auto &rk : required_keys) {
                if (jss_map.count(rk) == 0) {
                    throw Exception("SaveControlImp::settings(): Invalid settings object JSON, missing a required field: \"" + rk + "\"",
                                    GEOPM_ERROR_INVALID, __FILE__, __LINE__);
                }
            }
            if (!jss["name"].is_string() ||
                !is_json_int_in_range(jss["domain_type"], 0, GEOPM_NUM_DOMAIN - 1) ||
                !is_json_int_in_range(jss["domain_idx"], 0, INT_MAX) ||
                !jss["setting"].is_number() ||
                !std::isfinite(jss["setting"].number_value())) {
                throw Exception("SaveControlImp::settings(): Invalid settings object JSON, expected a string \"name\", "
                                "valid integer \"domain_type\" and \"domain_idx\", and finite \"setting\"",
                                GEOPM_ERROR_INVALID, __FILE__, __LINE__);
            }
            result.push_back(m_setting_s{jss["name"].string_value(),
                                         jss["domain_type"].int_value(),
                                         jss["domain_idx"].int_value(),
                                         jss["setting"].number_value()});
        }
        return result;
    }

    void SaveControlImp::write_json(const std::string &save_path) const
    {
        // Write a private temporary file, then rename it over save_path
        std::string tmp_path = save_path + ".XXXXXX";
        const int fd = mkostemp(tmp_path.data(), O_CLOEXEC);
        if (fd == -1) {
            throw Exception("SaveControlImp::write_json(): unable to create a temporary file for \"" + save_path + "\"",
                            errno ? errno : GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        const std::string contents = json();
        size_t num_written = 0;
        // mkostemp() applies the umask, which may deny the owner access
        int err = fchmod(fd, S_IRUSR | S_IWUSR) == -1 ? errno : 0;
        while (err == 0 && num_written < contents.size()) {
            const ssize_t ret = write(fd, contents.data() + num_written,
                                      contents.size() - num_written);
            if (ret > 0) {
                num_written += ret;
            }
            else if (ret == 0 || errno != EINTR) {
                err = ret == 0 ? EIO : errno;
            }
        }
        if (err == 0 && fsync(fd) == -1) {
            err = errno;
        }
        if (close(fd) == -1 && err == 0) {
            err = errno;
        }
        if (err == 0 && rename(tmp_path.c_str(), save_path.c_str()) == -1) {
            err = errno;
        }
        if (err != 0) {
            (void)unlink(tmp_path.c_str());
            throw Exception("SaveControlImp::write_json(): unable to write \"" + save_path + "\"",
                            err, __FILE__, __LINE__);
        }
    }

    void SaveControlImp::restore(IOGroup &io_group) const
    {
        const auto control_settings = settings();
        std::vector<bool> is_restored(control_settings.size(), false);

        const int max_restore_retries = 1;

        std::set<std::string> unwritten_controls;

        for (int restore_attempt = 0; restore_attempt <= max_restore_retries; restore_attempt++) {
            for (size_t setting_idx = 0; setting_idx < control_settings.size(); ++setting_idx) {
                if (is_restored[setting_idx]) {
                    continue;
                }
                const auto &ss = control_settings[setting_idx];
                if (!std::isfinite(ss.setting)) {
                    is_restored[setting_idx] = true;
                    continue;
                }
                try {
                    io_group.write_control(ss.name,
                                           ss.domain_type,
                                           ss.domain_idx,
                                           ss.setting);
                    is_restored[setting_idx] = true;
                }
                catch (...) {
                    if (restore_attempt == max_restore_retries) {
                        unwritten_controls.insert(ss.name);
                    }
                }
            }
        }
        if (!unwritten_controls.empty()) {
            std::string err_msg = "SaveControlImp::restore(): The following controls could not be restored: ";
            for (const auto &name : unwritten_controls) {
                err_msg += name + " ";
            }
            throw Exception(err_msg, GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
    }

    std::set<std::string> SaveControlImp::unsaved_controls(const std::set<std::string> &all_controls) const
    {
        std::set<std::string> result = all_controls;
        for (const auto &ss : settings()) {
            if (std::isfinite(ss.setting)) {
                result.erase(ss.name);
            }
        }
        return result;
    }


    std::vector<SaveControl::m_setting_s>
    SaveControlImp::settings(IOGroup &io_group,
                             const PlatformTopo &topo)
    {
        std::vector<m_setting_s> result;
        const std::string prefix = io_group.name() + "::";
        for (const auto &name : io_group.control_names()) {
            if (string_begins_with(name, prefix)) {
                const int dom_type = io_group.control_domain_type(name);
                const int num_dom = topo.num_domain(dom_type);
                for (int dom_idx = 0; dom_idx != num_dom; ++dom_idx) {
                    const double setting = io_group.read_signal(name,
                                                                dom_type,
                                                                dom_idx);
                    result.push_back({name,
                                      dom_type,
                                      dom_idx,
                                      setting});
                }
            }
        }
        return result;
    }
}
