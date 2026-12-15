/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */


#include "geopm/Agent.hpp"

#include <cmath>
#include <cstring>

#include <sstream>
#include <iostream>
#include <mutex>

#include "geopm_agent.h"
#include "geopm_plugin.hpp"
#include "geopm_pio.h"
#include "CPUActivityAgent.hpp"
#include "GPUActivityAgent.hpp"
#include "FFNetAgent.hpp"
#include "MonitorAgent.hpp"
#include "PowerBalancerAgent.hpp"
#include "PowerGovernorAgent.hpp"
#include "FrequencyMapAgent.hpp"
#include "FrequencyBalancerAgent.hpp"
#include "geopm/Environment.hpp"
#include "geopm/Helper.hpp"
#include "geopm/Exception.hpp"

namespace geopm
{
    const std::string Agent::m_num_sample_string = "NUM_SAMPLE";
    const std::string Agent::m_num_policy_string = "NUM_POLICY";
    const std::string Agent::m_sample_prefix = "SAMPLE_";
    const std::string Agent::m_policy_prefix = "POLICY_";
    const std::string Agent::M_PLUGIN_PREFIX = "libgeopmagent_";

    AgentFactory::AgentFactory()
    {
        register_plugin(MonitorAgent::plugin_name(),
                        MonitorAgent::make_plugin,
                        Agent::make_dictionary(MonitorAgent::policy_names(),
                                               MonitorAgent::sample_names()));
        register_plugin(PowerBalancerAgent::plugin_name(),
                        PowerBalancerAgent::make_plugin,
                        Agent::make_dictionary(PowerBalancerAgent::policy_names(),
                                               PowerBalancerAgent::sample_names()));
        register_plugin(PowerGovernorAgent::plugin_name(),
                        PowerGovernorAgent::make_plugin,
                        Agent::make_dictionary(PowerGovernorAgent::policy_names(),
                                               PowerGovernorAgent::sample_names()));
        register_plugin(FrequencyMapAgent::plugin_name(),
                        FrequencyMapAgent::make_plugin,
                        Agent::make_dictionary(FrequencyMapAgent::policy_names(),
                                               FrequencyMapAgent::sample_names()));
        register_plugin(CPUActivityAgent::plugin_name(),
                        CPUActivityAgent::make_plugin,
                        Agent::make_dictionary(CPUActivityAgent::policy_names(),
                                               CPUActivityAgent::sample_names()));
        register_plugin(GPUActivityAgent::plugin_name(),
                        GPUActivityAgent::make_plugin,
                        Agent::make_dictionary(GPUActivityAgent::policy_names(),
                                               GPUActivityAgent::sample_names()));
        register_plugin(FFNetAgent::plugin_name(),
                        FFNetAgent::make_plugin,
                        Agent::make_dictionary(FFNetAgent::policy_names(),
                                               FFNetAgent::sample_names()));
        register_plugin(FrequencyBalancerAgent::plugin_name(),
                        FrequencyBalancerAgent::make_plugin,
                        Agent::make_dictionary(FrequencyBalancerAgent::policy_names(),
                                               FrequencyBalancerAgent::sample_names()));
    }


    AgentFactory &agent_factory(void)
    {
        static AgentFactory instance;
        static bool is_once = true;
        static std::once_flag flag;
        if (is_once) {
            is_once = false;
            std::call_once(flag, plugin_load, Agent::M_PLUGIN_PREFIX);
        }
        return instance;
    }

    std::vector<std::string> Agent::agent_names(void)
    {
        return agent_factory().plugin_names();
    }

    std::unique_ptr<Agent> Agent::make_unique(const std::string &agent_name)
    {
        return agent_factory().make_plugin(agent_name);
    }

    std::vector<std::function<std::string(double)> > Agent::trace_formats(void) const
    {
#ifdef GEOPM_DEBUG
        static bool is_once = true;
        if (is_once) {
            is_once = false;
            std::cerr << "Warning: <geopm> Use of geopm::Agent::trace_formats() is deprecated, each Agent will be required implement this method in the future.\n";
        }
#endif
        return {};
    }

    int Agent::num_sample(const std::map<std::string, std::string> &dictionary)
    {
        auto it = dictionary.find(m_num_sample_string);
        if (it == dictionary.end()) {
            throw Exception("Agent::num_sample(): "
                            "Agent was not registered with plugin factory with the correct dictionary.",
                            GEOPM_ERROR_LOGIC, __FILE__, __LINE__);
        }
        const int num_sample = std::stoi(it->second);
        if (num_sample < 0) {
            throw Exception("Agent::num_sample(): "
                            "Agent was not registered with plugin factory with the correct dictionary.",
                            GEOPM_ERROR_LOGIC, __FILE__, __LINE__);
        }
        return num_sample;
    }

    int Agent::num_sample(const std::string &agent_name)
    {
        return Agent::num_sample(agent_factory().dictionary(agent_name));
    }

    int Agent::num_policy(const std::map<std::string, std::string> &dictionary)
    {
        auto it = dictionary.find(m_num_policy_string);
        if (it == dictionary.end()) {
            throw Exception("Agent::num_policy(): "
                            "Agent was not registered with plugin factory with the correct dictionary.",
                            GEOPM_ERROR_LOGIC, __FILE__, __LINE__);
        }
        const int num_policy = std::stoi(it->second);
        if (num_policy < 0) {
            throw Exception("Agent::num_policy(): "
                            "Agent was not registered with plugin factory with the correct dictionary.",
                            GEOPM_ERROR_LOGIC, __FILE__, __LINE__);
        }
        return num_policy;
    }

    int Agent::num_policy(const std::string &agent_name)
    {
        return Agent::num_policy(agent_factory().dictionary(agent_name));
    }

    std::vector<std::string> Agent::sample_names(const std::map<std::string, std::string> &dictionary)
    {
        const size_t num_names = num_sample(dictionary);
        std::vector<std::string> result(num_names);
        for (size_t name_idx = 0; name_idx != num_names; ++name_idx) {
            const std::string key = m_sample_prefix + std::to_string(name_idx);
            auto it = dictionary.find(key);
            if (it == dictionary.end()) {
                throw Exception("Agent::send_up_names(): Poorly formatted dictionary, could not find key: " + key,
                                GEOPM_ERROR_INVALID, __FILE__, __LINE__);
            }
            result[name_idx] = it->second;
        }
        return result;
    }

    std::vector<std::string> Agent::sample_names(const std::string &agent_name)
    {
        return Agent::sample_names(agent_factory().dictionary(agent_name));
    }

    std::vector<std::string> Agent::policy_names(const std::map<std::string, std::string> &dictionary)
    {
        const size_t num_names = num_policy(dictionary);
        std::vector<std::string> result(num_names);

        for (size_t name_idx = 0; name_idx != num_names; ++name_idx) {
            const std::string key = m_policy_prefix + std::to_string(name_idx);
            auto it = dictionary.find(key);
            if (it == dictionary.end()) {
                throw Exception("Agent::send_down_names(): Poorly formatted dictionary, could not find key: " + key,
                                GEOPM_ERROR_INVALID, __FILE__, __LINE__);
            }
            result[name_idx] = it->second;
        }
        return result;
    }

    std::vector<std::string> Agent::policy_names(const std::string &agent_name)
    {
        return Agent::policy_names(agent_factory().dictionary(agent_name));
    }

    std::map<std::string, std::string> Agent::make_dictionary(const std::vector<std::string> &policy_names,
                                                              const std::vector<std::string> &sample_names)
    {
        std::map<std::string, std::string> result;
        for (size_t sample_idx = 0; sample_idx != sample_names.size(); ++sample_idx) {
            const std::string key = m_sample_prefix + std::to_string(sample_idx);
            result[key] = sample_names[sample_idx];
        }
        result[m_num_sample_string] = std::to_string(sample_names.size());

        for (size_t policy_idx = 0; policy_idx != policy_names.size(); ++policy_idx) {
            const std::string key = m_policy_prefix + std::to_string(policy_idx);
            result[key] = policy_names[policy_idx];
        }
        result[m_num_policy_string] = std::to_string(policy_names.size());
        return result;
    }

    void Agent::aggregate_sample(const std::vector<std::vector<double> > &in_sample,
                                 const std::vector<std::function<double(const std::vector<double>&)> > &agg_func,
                                 std::vector<double> &out_sample)
    {
        const size_t num_children = in_sample.size();
        std::vector<double> child_sample(num_children);
        for (size_t sig_idx = 0; sig_idx < out_sample.size(); ++sig_idx) {
            for (size_t child_idx = 0; child_idx < num_children; ++child_idx) {
                child_sample[child_idx] = in_sample[child_idx][sig_idx];
            }
            out_sample[sig_idx] = agg_func[sig_idx](child_sample);
        }
    }
}

int geopm_agent_supported(const char *agent_name)
{
    int err = 0;
    try {
        geopm::Agent::num_policy(agent_name);
    }
    catch (const geopm::Exception &ex) {
        if (ex.err_value() == GEOPM_ERROR_INVALID) {
            err = GEOPM_ERROR_NO_AGENT;
        }
        else {
            err = ex.err_value();
        }
    }
    catch (...) {
        err = geopm::exception_handler(std::current_exception(), false);
    }
    return err;
}
int geopm_agent_num_policy(const char *agent_name,
                           int *num_policy)
{
    int err = 0;
    try {
        *num_policy = geopm::Agent::num_policy(agent_name);
    }
    catch (const geopm::Exception &ex) {
        if (ex.err_value() == GEOPM_ERROR_INVALID) {
            err = GEOPM_ERROR_NO_AGENT;
        }
        else {
            err = ex.err_value();
        }
    }
    catch (...) {
        err = geopm::exception_handler(std::current_exception(), false);
    }
    return err;
}

int geopm_agent_num_sample(const char *agent_name,
                           int *num_sample)
{
    int err = 0;
    try {
        *num_sample = geopm::Agent::num_sample(agent_name);
    }
    catch (const geopm::Exception &ex) {
        if (ex.err_value() == GEOPM_ERROR_INVALID) {
            err = GEOPM_ERROR_NO_AGENT;
        }
        else {
            err = ex.err_value();
        }
    }
    catch (...) {
        err = geopm::exception_handler(std::current_exception(), false);
    }
    return err;
}

int geopm_agent_policy_name(const char *agent_name,
                            int policy_idx,
                            size_t policy_name_max,
                            char *policy_name)
{
    if (policy_name == nullptr) {
        return GEOPM_ERROR_INVALID;
    }
    int num_policy = 0;
    int err = geopm_agent_num_policy(agent_name, &num_policy);
    if (!err && (policy_idx < 0 || policy_idx >= num_policy)) {
        err = GEOPM_ERROR_INVALID;
    }
    if (!err) {
        try {
            const std::string policy_name_cxx = geopm::Agent::policy_names(agent_name).at(policy_idx);
            if (policy_name_cxx.size() >= policy_name_max) {
                err = E2BIG;
            }
            if (!err) {
                std::memcpy(policy_name, policy_name_cxx.c_str(), policy_name_cxx.size() + 1);
            }
        }
        catch (const geopm::Exception &ex) {
            if (ex.err_value() == GEOPM_ERROR_INVALID) {
                err = GEOPM_ERROR_NO_AGENT;
            }
            else {
                err = ex.err_value();
            }
        }
        catch (...) {
            err = geopm::exception_handler(std::current_exception(), false);
        }
    }
    return err;
}

int geopm_agent_sample_name(const char *agent_name,
                            int sample_idx,
                            size_t sample_name_max,
                            char *sample_name)
{
    if (sample_name == nullptr) {
        return GEOPM_ERROR_INVALID;
    }
    int num_sample = 0;
    int err = geopm_agent_num_sample(agent_name, &num_sample);
    if (!err && (sample_idx < 0 || sample_idx >= num_sample)) {
        err = GEOPM_ERROR_INVALID;
    }
    if (!err) {
        try {
            const std::string sample_name_cxx = geopm::Agent::sample_names(agent_name).at(sample_idx);
            if (sample_name_cxx.size() >= sample_name_max) {
                err = E2BIG;
            }
            if (!err) {
                std::memcpy(sample_name, sample_name_cxx.c_str(), sample_name_cxx.size() + 1);
            }
        }
        catch (const geopm::Exception &ex) {
            if (ex.err_value() == GEOPM_ERROR_INVALID) {
                err = GEOPM_ERROR_NO_AGENT;
            }
            else {
                err = ex.err_value();
            }
        }
        catch (...) {
            err = geopm::exception_handler(std::current_exception(), false);
        }
    }
    return err;

}

int geopm_agent_policy_json(const char *agent_name,
                            const double *policy_array,
                            size_t json_string_max,
                            char *json_string)
{
    int num_policy = 0;
    int err = geopm_agent_num_policy(agent_name, &num_policy);
    if (!err) {
        err = geopm_agent_policy_json_partial(agent_name, num_policy, policy_array,
                                              json_string_max, json_string);
    }
    return err;
}

int geopm_agent_policy_json_partial(const char *agent_name,
                                    size_t policy_array_size,
                                    const double *policy_array,
                                    size_t json_string_max,
                                    char *json_string)
{
    std::stringstream output_str;
    char policy_name[GEOPM_NAME_MAX];
    std::string policy_value;
    int num_policy = 0;
    int err = geopm_agent_num_policy(agent_name, &num_policy);
    if (!err && (num_policy < 0 || policy_array_size > (size_t)num_policy)) {
        err = GEOPM_ERROR_INVALID;
    }
    try {
        if (!err) {
            output_str << "{";
            for (size_t i = 0; !err && i < policy_array_size; ++i) {
                if (i > 0) {
                    output_str << ", ";
                }
                err = geopm_agent_policy_name(agent_name, i, GEOPM_NAME_MAX, policy_name);
                if (std::isnan(policy_array[i])) {
                    policy_value = "\"NAN\"";
                }
                else {
                    policy_value = geopm::string_format_double(policy_array[i]);
                }
                output_str << "\"" << policy_name << "\": " << policy_value;
            }
            output_str << "}";
        }
    }
    catch (...) {
        err = geopm::exception_handler(std::current_exception(), false);
    }

    if (!err) {
        const std::string output = output_str.str();
        if (json_string == nullptr || output.size() >= json_string_max) {
            err = GEOPM_ERROR_INVALID;
        }
        if (!err) {
            std::memcpy(json_string, output.c_str(), output.size() + 1);
        }
    }
    return err;
}

int geopm_agent_name(int agent_idx,
                     size_t agent_name_max,
                     char *agent_name)
{
    if (agent_name == nullptr) {
        return GEOPM_ERROR_INVALID;
    }
    int err = 0;
    try {
        const std::vector<std::string> agent_names = geopm::Agent::agent_names();
        const std::string &name = agent_names.at(agent_idx);
        if (name.size() >= agent_name_max) {
            err = GEOPM_ERROR_INVALID;
        }
        if (!err) {
            std::memcpy(agent_name, name.c_str(), name.size() + 1);
        }
    }
    catch (...) {
        err = geopm::exception_handler(std::current_exception(), false);
    }
    return err;
}

int geopm_agent_num_avail(int* num_agent)
{
    int err = 0;
    try {
        const std::vector<std::string> agent_names = geopm::Agent::agent_names();
        *num_agent = agent_names.size();
    }
    catch (...) {
        err = geopm::exception_handler(std::current_exception(), false);
    }
    return err;
}

// geopm_agent_enforce_policy is defined in Controller.cpp
