/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "geopm/ServiceProxy.hpp"
#ifdef GEOPM_ENABLE_GRPC
#include "GRPCServiceProxy.hpp"
#endif

#include <sstream>
#include <iostream>
#include <unistd.h>

#include "geopm/PlatformIO.hpp"
#include "geopm/Exception.hpp"
#include "geopm/Helper.hpp"
#include "SDBus.hpp"
#include "SDBusMessage.hpp"


namespace geopm
{

    std::unique_ptr<ServiceProxy> ServiceProxy::make_unique(void)
    {
#ifdef GEOPM_ENABLE_GRPC
        std::unique_ptr<ServiceProxy> result;
        try {
            result = geopm::make_unique<GRPCServiceProxy>();
        }
        catch (const Exception &ex) {
#ifdef GEOPM_DEBUG
            std::cerr << "Warning: Could not create GRPCServiceProxy: " << ex.what() << "\n";
#endif
            // Fall back to DBus service proxy
            result = geopm::make_unique<ServiceProxyImp>();
        }
        return result;
#else
        return geopm::make_unique<ServiceProxyImp>();
#endif
    }

    ServiceProxyImp::ServiceProxyImp()
        : ServiceProxyImp(SDBus::make_unique())
    {

    }

    ServiceProxyImp::ServiceProxyImp(std::shared_ptr<SDBus> bus)
        : m_bus(std::move(bus))
    {

    }

    void ServiceProxyImp::platform_get_user_access(std::vector<std::string> &signal_names,
                                                   std::vector<std::string> &control_names)
    {
        const std::shared_ptr<SDBusMessage> bus_message =
            m_bus->call_method("PlatformGetUserAccess");

        bus_message->enter_container(SDBusMessage::M_MESSAGE_TYPE_STRUCT, "asas");
        signal_names = read_string_array(bus_message);
        control_names = read_string_array(bus_message);
        bus_message->exit_container();
    }

    std::vector<signal_info_s> ServiceProxyImp::platform_get_signal_info(
        const std::vector<std::string> &signal_names)
    {
        std::vector<signal_info_s> result;
        std::shared_ptr<SDBusMessage> bus_message =
            m_bus->make_call_message("PlatformGetSignalInfo");
        bus_message->append_strings(signal_names);
        const std::shared_ptr<SDBusMessage> bus_reply = m_bus->call_method(std::move(bus_message));
        bus_reply->enter_container(SDBusMessage::M_MESSAGE_TYPE_ARRAY, "(ssiiii)");
        bus_reply->enter_container(SDBusMessage::M_MESSAGE_TYPE_STRUCT, "ssiiii");
        while (bus_reply->was_success()) {
            std::string name = bus_reply->read_string();
            std::string description = bus_reply->read_string();
            const int domain = bus_reply->read_integer();
            const int aggregation = bus_reply->read_integer();
            const int string_format = bus_reply->read_integer();
            const int behavior = bus_reply->read_integer();
            bus_reply->exit_container();
            result.push_back({std::move(name), std::move(description), domain, aggregation,
                              string_format, behavior});
            bus_reply->enter_container(SDBusMessage::M_MESSAGE_TYPE_STRUCT, "ssiiii");
        }
        bus_reply->exit_container();
        return result;
    }

    std::vector<control_info_s> ServiceProxyImp::platform_get_control_info(
        const std::vector<std::string> &control_names)
    {
        std::vector<control_info_s> result;
        std::shared_ptr<SDBusMessage> bus_message =
            m_bus->make_call_message("PlatformGetControlInfo");
        bus_message->append_strings(control_names);
        const std::shared_ptr<SDBusMessage> bus_reply = m_bus->call_method(std::move(bus_message));
        bus_reply->enter_container(SDBusMessage::M_MESSAGE_TYPE_ARRAY, "(ssi)");
        bus_reply->enter_container(SDBusMessage::M_MESSAGE_TYPE_STRUCT, "ssi");
        while (bus_reply->was_success()) {
            std::string name = bus_reply->read_string();
            std::string description = bus_reply->read_string();
            const int domain = bus_reply->read_integer();
            bus_reply->exit_container();
            result.push_back({std::move(name), std::move(description), domain});
            bus_reply->enter_container(SDBusMessage::M_MESSAGE_TYPE_STRUCT, "ssi");
        }
        bus_reply->exit_container();
        return result;
    }

    void ServiceProxyImp::platform_open_session(void)
    {
        (void)m_bus->call_method("PlatformOpenSession");
    }

    void ServiceProxyImp::platform_close_session(void)
    {
        (void)m_bus->call_method("PlatformCloseSession");
    }

    void ServiceProxyImp::platform_start_batch(const std::vector<struct geopm_request_s> &signal_config,
                                               const std::vector<struct geopm_request_s> &control_config,
                                               int &server_pid,
                                               std::string &server_key)
    {
        std::shared_ptr<SDBusMessage> bus_message = m_bus->make_call_message("PlatformStartBatch");
        bus_message->open_container(SDBusMessage::M_MESSAGE_TYPE_ARRAY, "(iis)");
        for (const auto &sig_it : signal_config) {
            bus_message->append_request(sig_it);
        }
        bus_message->close_container();

        bus_message->open_container(SDBusMessage::M_MESSAGE_TYPE_ARRAY, "(iis)");
        for (const auto &cont_it : control_config) {
            bus_message->append_request(cont_it);
        }
        bus_message->close_container();

        const std::shared_ptr<SDBusMessage> bus_reply = m_bus->call_method(std::move(bus_message));
        bus_reply->enter_container(SDBusMessage::M_MESSAGE_TYPE_STRUCT, "is");
        server_pid = bus_reply->read_integer();
        server_key = bus_reply->read_string();
        bus_reply->exit_container();
    }

    void ServiceProxyImp::platform_stop_batch(int server_pid)
    {
        m_bus->call_method("PlatformStopBatch", server_pid);
    }

    double ServiceProxyImp::platform_read_signal(const std::string &signal_name,
                                                 int domain,
                                                 int domain_idx)
    {
        const std::shared_ptr<SDBusMessage> reply_message = m_bus->call_method("PlatformReadSignal",
                                                                               signal_name,
                                                                               domain,
                                                                               domain_idx);
        return reply_message->read_double();
    }

    void ServiceProxyImp::platform_write_control(const std::string &control_name,
                                                 int domain,
                                                 int domain_idx,
                                                 double setting)
    {
        (void)m_bus->call_method("PlatformWriteControl",
                                 control_name,
                                 domain,
                                 domain_idx,
                                 setting);
    }

    void ServiceProxyImp::platform_restore_control()
    {
        m_bus->call_method("PlatformRestoreControl");
    }

    std::string ServiceProxyImp::topo_get_cache(void)
    {
        const std::shared_ptr<SDBusMessage> reply_message = m_bus->call_method("TopoGetCache");
        return reply_message->read_string();
    }

    void ServiceProxyImp::platform_start_profile(const std::string &profile_name)
    {
        (void)m_bus->call_method("PlatformStartProfile",
                                 profile_name);
    }

    void ServiceProxyImp::platform_stop_profile(const std::vector<std::string> &region_names)
    {
        std::shared_ptr<SDBusMessage> bus_message = m_bus->make_call_message("PlatformStopProfile");
        bus_message->append_strings(region_names);
        (void)m_bus->call_method(std::move(bus_message));
    }

    std::vector<int> ServiceProxyImp::platform_get_profile_pids(const std::string &profile_name)
    {
        std::vector<int> result;
        const std::shared_ptr<SDBusMessage> bus_reply = m_bus->call_method("PlatformGetProfilePids",
                                                                           profile_name);
        bus_reply->enter_container(SDBusMessage::M_MESSAGE_TYPE_ARRAY, "i");
        int pid = bus_reply->read_integer();
        while (bus_reply->was_success()) {
            result.push_back(pid);
            pid = bus_reply->read_integer();
        }
        bus_reply->exit_container();
        return result;
    }

    std::vector<std::string> ServiceProxyImp::platform_pop_profile_region_names(const std::string &profile_name)
    {
        std::shared_ptr<SDBusMessage> bus_reply = m_bus->call_method("PlatformPopProfileRegionNames",
                                                                     profile_name);
        return read_string_array(std::move(bus_reply));
    }

    std::vector<std::string> ServiceProxyImp::read_string_array(
        std::shared_ptr<SDBusMessage> bus_message)
    {
        std::vector<std::string> result;
        bus_message->enter_container(SDBusMessage::M_MESSAGE_TYPE_ARRAY, "s");
        std::string str = bus_message->read_string();
        while (bus_message->was_success()) {
            result.push_back(str);
            str = bus_message->read_string();
        }
        bus_message->exit_container();
        return result;
    }
}

extern "C" {
    int geopm_pio_profile_pids(const char *profile_name, int max_num_pid, int *num_pid, int *pid)
    {
        int result = 0;
        try {
            auto service_proxy = geopm::ServiceProxy::make_unique();
            auto pid_vec = service_proxy->platform_get_profile_pids(profile_name);
            int result_len = pid_vec.size();
            bool is_overflow = false;
            if (result_len > max_num_pid) {
                result_len = max_num_pid;
                is_overflow = true;
            }
            std::copy(pid_vec.begin(), pid_vec.begin() + result_len, pid);
            if (is_overflow) {
                throw geopm::Exception("geopm_pio_profile_pids(): Number of profile PIDs is greater than length of array",
                                       GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
            }
        }
        catch (...) {
            result = geopm::exception_handler(std::current_exception());
            result = result < 0 ? result : GEOPM_ERROR_RUNTIME;
        }
        return result;
    }
}
