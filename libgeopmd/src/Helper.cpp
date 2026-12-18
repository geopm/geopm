/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */


#include "geopm/Helper.hpp"

#include <unistd.h>
#include <dirent.h>
#include <cstring>
#include <cerrno>
#include <cstdlib>
#include <sys/stat.h>
#ifdef GEOPM_ENABLE_LIBCAP
#include <sys/capability.h>
#else
#include <linux/capability.h>
#include <sys/syscall.h>
#endif

#include <climits>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <locale>
#include <sstream>
#include <algorithm>
#include <map>
#include <string>
#include <iostream>
#include "geopm_field.h"
#include "geopm/Exception.hpp"
#include "geopm/PlatformIO.hpp"
#include "geopm/PlatformTopo.hpp"


namespace geopm
{
    std::string read_file(const std::string &path)
    {
        std::ifstream input_file(path, std::ifstream::in);
        if (!input_file.is_open()) {
            throw Exception("Helper::" + std::string(__func__) + "(): file \"" + path +
                            "\" could not be opened",
                            errno ? errno : GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        std::stringstream buffer;
        buffer << input_file.rdbuf();
        input_file.close();
        if (!buffer.good()) {
            throw Exception("Helper::" + std::string(__func__) + "(): input file invalid",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }

        return buffer.str();
    }

    double read_double_from_file(const std::string &path, const std::string &expected_units)
    {
        const std::string separators(" \t\n\0", 4);
        auto file_contents = read_file(path);
        size_t value_length = 0;
        auto value = std::stod(file_contents, &value_length);
        auto units_offset = file_contents.find_first_not_of(separators, value_length);
        auto units_end = file_contents.find_last_not_of(separators);
        auto units_length = units_end == std::string::npos
                                ? std::string::npos
                                : units_end - units_offset + 1;
        const bool units_exist = units_offset != std::string::npos;
        const bool units_are_expected = !expected_units.empty();

        if ((units_exist != units_are_expected) ||
            (units_exist &&
             (units_offset == value_length ||
              file_contents.substr(units_offset, units_length) != expected_units))) {
            throw Exception("Unexpected format in " + path, GEOPM_ERROR_RUNTIME,
                            __FILE__, __LINE__);
        }
        return value;
    }

    void write_file(const std::string &path, const std::string &contents)
    {
        std::ofstream output_file(path, std::ofstream::out);
        if (!output_file.is_open()) {
            throw Exception("Helper::" + std::string(__func__) + "(): file \"" + path +
                            "\" could not be opened for writing",
                            errno ? errno : GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        output_file.seekp(0, std::ios::beg);
        errno = 0;
        output_file.write(contents.c_str(), contents.size());
        output_file.close();
        if (output_file.fail()) {
            throw Exception("Helper::" + std::string(__func__) + "(): file \"" + path +
                            "\" could not be written",
                            errno ? errno : GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
    }

    std::vector<std::string> string_split(const std::string &str,
                                          const std::string &delim)
    {
        if (delim.empty()) {
            throw Exception("Helper::" + std::string(__func__) + "(): invalid delimiter",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        std::vector<std::string> pieces;
        if (!str.empty()) {
            size_t start_pos = 0;
            size_t del_pos = str.find(delim);
            while (del_pos != std::string::npos) {
                pieces.push_back(str.substr(start_pos, del_pos - start_pos));
                start_pos = del_pos + delim.size();
                del_pos = str.find(delim, start_pos);
            }
            // add the last piece
            pieces.push_back(str.substr(start_pos));
        }
        return pieces;
    }

    std::string string_join(const std::vector<std::string> &list,
                            const std::string &delim)
    {
        std::ostringstream result;
        if (!list.empty()) {
            auto back_it = list.end() - 1;
            for (auto str_it = list.begin(); str_it != back_it; ++str_it) {
                result << *str_it << delim;
            }
            result << *back_it;
        }
        return result.str();
    }

    std::string hostname(void)
    {
        char hostname[HOST_NAME_MAX + 1] = {};
        const int err = gethostname(hostname, sizeof(hostname));
        if (err) {
            throw Exception("Helper::hostname() gethostname() failed",
                            errno ? errno : GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        hostname[sizeof(hostname) - 1] = '\0';
        return hostname;
    }

    std::vector<std::string> list_directory_files(const std::string &path)
    {
        std::vector<std::string> file_list;
        DIR *did = opendir(path.c_str());
        if (did) {
            struct dirent *entry = nullptr;
            while ((entry = readdir(did))) {
                file_list.emplace_back(entry->d_name);
            }
            closedir(did);
        }
        else if (path != GEOPM_DEFAULT_PLUGIN_PATH) {
            // Default plugin path may not be valid in some cases, e.g. when running unit tests
            // before installing
            throw Exception("Helper::" + std::string(__func__) + "(): failed to open directory '" + path + "': " + strerror(errno),
                            GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        return file_list;
    }

    bool string_begins_with(const std::string &str, const std::string &key)
    {
        return (str.find(key) == 0);
    }

    bool string_ends_with(std::string str, std::string key)
    {
        std::reverse(str.begin(), str.end());
        std::reverse(key.begin(), key.end());
        return string_begins_with(str, key);
    }

    std::string string_format_double(double signal)
    {
        std::ostringstream result;
        result.imbue(std::locale::classic());
        result << std::setprecision(16) << signal;
        return result.str();
    }

    std::string string_format_float(double signal)
    {
        std::ostringstream result;
        result.imbue(std::locale::classic());
        result << std::setprecision(6) << signal;
        return result.str();
    }

    std::string string_format_integer(double signal)
    {
        if (std::isnan(signal)) {
            return string_format_float(signal);
        }
        return std::to_string(static_cast<long long>(signal));
    }

    std::string string_format_hex(double signal)
    {
        if (std::isnan(signal)) {
            return "NAN";
        }
        std::ostringstream result;
        result.imbue(std::locale::classic());
        result << "0x" << std::hex << std::setfill('0') << std::setw(8)
               << static_cast<uint64_t>(signal);
        return result.str();
    }

    std::string string_format_raw64(double signal)
    {
        std::ostringstream result;
        result.imbue(std::locale::classic());
        result << "0x" << std::hex << std::setfill('0') << std::setw(16)
               << geopm_signal_to_field(signal);
        return result.str();
    }


    std::function<std::string(double)> string_format_type_to_function(int format_type)
    {
        static const std::map<int, std::function<std::string(double)> > function_map {
            {STRING_FORMAT_DOUBLE, string_format_double},
            {STRING_FORMAT_INTEGER, string_format_integer},
            {STRING_FORMAT_HEX, string_format_hex},
            {STRING_FORMAT_RAW64, string_format_raw64},
        };
        auto it = function_map.find(format_type);
        if (it == function_map.end()) {
            throw Exception("geopm::string_format_function(): format_type out of range: " + std::to_string(format_type),
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        return it->second;
    }

    std::function<std::string(double)> string_format_name_to_function(const std::string &format_name)
    {
        static const std::map<std::string, std::function<std::string(double)> > function_map {
            {"double", string_format_double},
            {"integer", string_format_integer},
            {"hex", string_format_hex},
            {"raw64", string_format_raw64},
        };
        auto it = function_map.find(format_name);
        if (it == function_map.end()) {
            throw Exception("geopm::string_format_function(): format_name unknown: " + format_name,
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        return it->second;
    }

    int string_format_function_to_type(std::function<std::string(double)> format_function)
    {
        std::map<decltype(&string_format_double), int> function_map = {
            {string_format_double, STRING_FORMAT_DOUBLE},
            {string_format_integer, STRING_FORMAT_INTEGER},
            {string_format_hex, STRING_FORMAT_HEX},
            {string_format_raw64, STRING_FORMAT_RAW64},
        };
        auto f_ref = *(format_function.target<decltype(&string_format_double)>());
        auto result = function_map.find(f_ref);
        if (result == function_map.end()) {
            throw Exception("string_format_function_to_type(): unknown format function.",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        return result->second;
    }

    std::string get_env(const std::string &name)
    {
        std::string env_string;
        const char *check_string = getenv(name.c_str());
        if (check_string != nullptr) {
            env_string = check_string;
        }
        return env_string;
    }

    int verbosity_level(void)
    {
        int result = 0;
#ifdef GEOPM_DEBUG
        // Default verbosity is 2 when configured with --enable-debug
        result = 2;
#endif
        const std::string verb_str = geopm::get_env("GEOPM_VERBOSITY");
        try {
            result = std::stoi(verb_str);
        }
        catch (const std::invalid_argument &ex) {
        }
        catch (const std::out_of_range &ex) {
        }
        return result;
    }


    unsigned int pid_to_uid(const int pid) {
        int err = 0;
        const std::string proc_path = "/proc/" + std::to_string(pid);
        struct stat stat_struct;
        err = stat(proc_path.c_str(), &stat_struct);
        if (err) {
            throw Exception("pid_to_uid(): ", errno ? errno : GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        return stat_struct.st_uid;
    };

    unsigned int pid_to_gid(const int pid) {
        int err = 0;
        const std::string proc_path = "/proc/" + std::to_string(pid);
        struct stat stat_struct;
        err = stat(proc_path.c_str(), &stat_struct);
        if (err) {
            throw Exception("pid_to_gid(): ", errno ? errno : GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        return stat_struct.st_gid;
    };

    std::unique_ptr<cpu_set_t, std::function<void(cpu_set_t *)> >
        make_cpu_set(int num_cpu, const std::set<int> &cpu_enabled)
    {
        if (num_cpu < 128) {
            num_cpu = 128;
        }
        std::unique_ptr<cpu_set_t, std::function<void(cpu_set_t *)> > result(
            CPU_ALLOC(num_cpu),
            [](cpu_set_t *ptr)
            {
                CPU_FREE(ptr);
            });

        auto enabled_it = cpu_enabled.cbegin();
        for (int cpu_idx = 0; cpu_idx != num_cpu; ++cpu_idx) {
            if (enabled_it != cpu_enabled.cend() &&
                *enabled_it == cpu_idx) {
                CPU_SET(cpu_idx, result.get());
                ++enabled_it;
            }
            else {
                CPU_CLR(cpu_idx, result.get());
            }
        }
        return result;
    }

    bool has_cap_sys_admin(void)
    {
        return has_cap_sys_admin(getpid());
    }

#ifdef GEOPM_ENABLE_LIBCAP

    bool has_cap_sys_admin(int pid)
    {
        if (pid <= 0) {
            throw Exception("geopm::has_cap_sys_admin(): invalid pid: " + std::to_string(pid),
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        cap_t cap = cap_get_pid(pid);
        if (cap == nullptr) {
            throw Exception("geopm::has_cap_sysadmin(): cap_get_pid(3) failed, pid = " + std::to_string(pid),
                            errno ? errno : GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        cap_flag_value_t flag_value = CAP_CLEAR;
        const int flag_err = cap_get_flag(cap, CAP_SYS_ADMIN, CAP_EFFECTIVE, &flag_value);
        const int free_err = cap_free(cap);
        if (flag_err != 0) {
            throw Exception("geopm::has_cap_sysadmin(): cap_get_flag(3) failed",
                            GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        if (free_err != 0) {
            throw Exception("geopm::has_cap_sysadmin(): cap_free(3) failed",
                            GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        return flag_value == CAP_SET;
    }

#else

    bool has_cap_sys_admin(int pid)
    {
        if (pid <= 0) {
            throw Exception("geopm::has_cap_sys_admin(): invalid pid: " + std::to_string(pid),
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        struct __user_cap_header_struct header {
            _LINUX_CAPABILITY_VERSION_3,
            pid
        };
        struct __user_cap_data_struct data[2] = {};
        const int err = syscall(SYS_capget, &header, &data);
        if (err != 0) {
            throw Exception("geopm::has_cap_sysadmin(): syscall(2) to capget(2) failed",
                            GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        return (data[0].effective & (1U << CAP_SYS_ADMIN)) != 0;
    }

#endif

    DeprecationWarning::DeprecationWarning(const std::string &function, const std::string &message)
    {
        std::cerr << "Warning: " << function << " has been deprecated: " << message << ".\n";
    }

    std::string read_symlink_target(const std::string &symlink_path)
    {
        std::string target;
        int err = 0;
        struct stat stat_buf;

        err = lstat(symlink_path.c_str(), &stat_buf);
        if (err) {
            throw Exception("read_symlink_target(): failed to lstat " + symlink_path,
                            errno ? errno : GEOPM_ERROR_RUNTIME,
                            __FILE__, __LINE__);
        }


        const size_t symlink_strlen = stat_buf.st_size > 0
            ? stat_buf.st_size
            : GEOPM_MESSAGE_MAX; // May happen for symlinks in sysfs
        target.resize(symlink_strlen);
        err = readlink(symlink_path.c_str(), &target[0], symlink_strlen);
        if (err == -1) {
            throw Exception("read_symlink_target(): failed to readlink " + symlink_path,
                            errno ? errno : GEOPM_ERROR_RUNTIME,
                            __FILE__, __LINE__);
        }
        return target;
    }

    void enable_fixed_counters(PlatformIO &pio)
    {
        pio.write_control("MSR::PERF_GLOBAL_CTRL:EN_FIXED_CTR0", GEOPM_DOMAIN_BOARD, 0, 1);
        pio.write_control("MSR::FIXED_CTR_CTRL:EN0_OS", GEOPM_DOMAIN_BOARD, 0, 1);
        pio.write_control("MSR::FIXED_CTR_CTRL:EN0_USR", GEOPM_DOMAIN_BOARD, 0, 1);
        pio.write_control("MSR::FIXED_CTR_CTRL:EN0_PMI", GEOPM_DOMAIN_BOARD, 0, 0);

        pio.write_control("MSR::PERF_GLOBAL_CTRL:EN_FIXED_CTR1", GEOPM_DOMAIN_BOARD, 0, 1);
        pio.write_control("MSR::FIXED_CTR_CTRL:EN1_OS", GEOPM_DOMAIN_BOARD, 0, 1);
        pio.write_control("MSR::FIXED_CTR_CTRL:EN1_USR", GEOPM_DOMAIN_BOARD, 0, 1);
        pio.write_control("MSR::FIXED_CTR_CTRL:EN1_PMI", GEOPM_DOMAIN_BOARD, 0, 0);

        pio.write_control("MSR::PERF_GLOBAL_CTRL:EN_FIXED_CTR2", GEOPM_DOMAIN_BOARD, 0, 1);
        pio.write_control("MSR::FIXED_CTR_CTRL:EN2_OS", GEOPM_DOMAIN_BOARD, 0, 1);
        pio.write_control("MSR::FIXED_CTR_CTRL:EN2_USR", GEOPM_DOMAIN_BOARD, 0, 1);
        pio.write_control("MSR::FIXED_CTR_CTRL:EN2_PMI", GEOPM_DOMAIN_BOARD, 0, 0);

        pio.write_control("MSR::PERF_GLOBAL_OVF_CTRL:CLEAR_OVF_FIXED_CTR0", GEOPM_DOMAIN_BOARD, 0, 0);
        pio.write_control("MSR::PERF_GLOBAL_OVF_CTRL:CLEAR_OVF_FIXED_CTR1", GEOPM_DOMAIN_BOARD, 0, 0);
        pio.write_control("MSR::PERF_GLOBAL_OVF_CTRL:CLEAR_OVF_FIXED_CTR2", GEOPM_DOMAIN_BOARD, 0, 0);
    }

    bool is_all_nan(const std::vector<double> &vec)
    {
        return std::all_of(vec.begin(), vec.end(),
                           [](double x) -> bool { return std::isnan(x); });
    }

    std::set<int> get_cpuset(int pid)
    {
        std::set<int> result;
        std::string cpuset_cgroup;
        const std::string proc_path = (pid == 0 ? "/proc/self/cpuset" : "/proc/" + std::to_string(pid) + "/cpuset");
        try {
            cpuset_cgroup = read_file(proc_path);
            cpuset_cgroup.erase(std::remove(cpuset_cgroup.begin(), cpuset_cgroup.end(), '\n'), cpuset_cgroup.end());
        }
        catch (const Exception &ex) {
            throw Exception("Helper::get_cpuset(): Failed to read " + proc_path,
                            GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }

        const std::vector<std::string> possible_paths = {
            "/sys/fs/cgroup/cpuset" + cpuset_cgroup + "/cpuset.effective_cpus",
            "/sys/fs/cgroup" + cpuset_cgroup + "/cpuset.cpus.effective"
        };

        std::string cpus_content;
        std::string cpuset_file;
        bool found_file = false;

        for (const auto &path : possible_paths) {
            try {
                cpus_content = read_file(path);
                cpus_content.erase(std::remove(cpus_content.begin(), cpus_content.end(), '\n'), cpus_content.end());
                cpuset_file = path;
                found_file = true;
                break;
            }
            catch (const Exception &ex) {
                // Continue trying other paths
            }
        }

        if (!found_file) {
            throw Exception("Helper::get_cpuset(): Failed to read cpuset effective CPUs from any expected location",
                            GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }

        const std::vector<std::string> ranges = string_split(cpus_content, ",");
        for (const auto &range : ranges) {
            const size_t hyphen_pos = range.find('-');
            if (hyphen_pos == std::string::npos) {
                // Single CPU number
                try {
                    result.insert(std::stoi(range));
                }
                catch (const std::exception &ex) {
                    throw Exception("Helper::get_cpuset(): Invalid CPU number in " + cpuset_file,
                                    GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
                }
            }
            else {
                // CPU range (e.g., "0-207")
                try {
                    const int start = std::stoi(range.substr(0, hyphen_pos));
                    const int end = std::stoi(range.substr(hyphen_pos + 1));
                    for (int cpu = start; cpu <= end; ++cpu) {
                        result.insert(cpu);
                    }
                }
                catch (const std::exception &ex) {
                    throw Exception("Helper::get_cpuset(): Invalid CPU range in " + cpuset_file,
                                    GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
                }
            }
        }
        return result;
    }
}
