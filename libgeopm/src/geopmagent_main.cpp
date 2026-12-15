/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <cstdlib>
#include <unistd.h>
#include <cerrno>
#include <cmath>

#include <iostream>
#include <string>
#include <vector>

#include "geopm_agent.h"
#include "geopm_error.h"
#include "geopm_hash.h"
#include "geopm/Agent.hpp"
#include "geopm/Helper.hpp"
#include "OptionParser.hpp"


enum geopmagent_const {
    GEOPMAGENT_STRING_LENGTH = 512,
    GEOPMAGENT_DOUBLE_LENGTH = 100,
    GEOPMAGENT_POLICY_MAX = 255,
};

static int main_imp(int argc, char **argv);

int main(int argc, char **argv)
{
    int err = 0;
    try {
        err = main_imp(argc, argv);
    }
    catch (const geopm::Exception &ex) {
        std::cerr << "Error: geopmagent: " << ex.what() << "\n\n";
        err = ex.err_value();
    }
    return err;
}

static int main_imp(int argc, char **argv)
{
    geopm::OptionParser parser{"geopmagent", std::cout, std::cerr, ""};
    parser.add_option("agent", 'a', "agent", "", "specify the name of the agent");
    parser.add_option("policy", 'p', "policy", "",
                      "values to be set for each policy in a comma-separated list");
    parser.add_example_usage("");
    parser.add_example_usage("[-a AGENT] [-p POLICY0,POLICY1,...]");
    const bool early_exit = parser.parse(argc, argv);
    if (early_exit) {
        return 0;
    }

    int err = 0;
    auto pos_args = parser.get_positional_args();
    if (pos_args.size() > 0) {
        std::cerr << "Error: The following positional argument(s) are in error:" << std::endl;
        for (const std::string &arg : pos_args) {
            std::cerr << arg << std::endl;
        }
        err = EINVAL;
    }

    int output_num = 0;
    char error_str[GEOPMAGENT_STRING_LENGTH] = {0};
    char output_str[GEOPMAGENT_POLICY_MAX * GEOPMAGENT_DOUBLE_LENGTH] = {0};
    std::string agent;
    std::string policy;

    try {
        agent = parser.get_value("agent");
        policy = parser.get_value("policy");
    }
    catch (...)
    {
        err = geopm::exception_handler(std::current_exception(), false);
    }

    if (!err && argc == 1) {
        err = geopm_agent_num_avail(&output_num);
        if (!err) {
            for(int i = 0; !err && i < output_num; ++i) {
                err = geopm_agent_name(i, sizeof(output_str), output_str);
                if (!err) {
                    std::cout << output_str << "\n";
                }
            }
        }
    }
    else if (!err && !agent.empty() && policy.empty()) {
        err = geopm_agent_supported(agent.c_str());

        // Policies
        if (!err) {
            err = geopm_agent_num_policy(agent.c_str(), &output_num);
        }

        if (!err) {
            std::cout << "Policy: ";
            for (int i = 0; !err && i < output_num; ++i) {
                err = geopm_agent_policy_name(agent.c_str(), i, sizeof(output_str), output_str);
                if (!err) {
                    if (i > 0) {
                        std::cout << ",";
                    }
                    std::cout << output_str;
                }
            }
            if (!err && output_num == 0) {
                std::cout << "(none)\n";
            }
            else {
                std::cout << "\n";
            }
        }

        // Samples
        if (!err) {
            err = geopm_agent_num_sample(agent.c_str(), &output_num);
        }

        if (!err) {
            std::cout << "Sample: ";
            for (int i = 0; !err && i < output_num; ++i) {
                err = geopm_agent_sample_name(agent.c_str(), i, sizeof(output_str), output_str);
                if (!err) {
                    if (i > 0) {
                        std::cout << ",";
                    }
                    std::cout << output_str;
                }
            }
            if (!err && output_num == 0) {
                std::cout << "(none)\n";
            }
            else {
                std::cout << "\n";
            }
        }
    }
    else if (!err) {

        if (agent.empty()) {
            std::cerr << "Error: Agent (-a) must be specified to create a policy.\n";
            err = EINVAL;
        }

        int num_policy = 0;
        if (!err) {
            err = geopm_agent_num_policy(agent.c_str(), &num_policy);
        }

        std::vector<double> policy_vals;
        if (!err) {
            if (num_policy > 0) {
                const std::vector<std::string> policy_names = geopm::Agent::policy_names(agent);
                const std::vector<std::string> tokens = geopm::string_split(policy, ",");
                for (const std::string &tok : tokens) {
                    if (tok.empty()) {
                        continue;
                    }
                    if (policy_vals.size() >= static_cast<size_t>(num_policy)) {
                        std::cerr << "Error: Number of policies read from command line is greater than expected for agent.\n";
                        err = EINVAL;
                        break;
                    }
                    char *endptr = nullptr; // NOLINT(misc-const-correctness)  // strtod() requires char **
                    const double val = std::strtod(tok.c_str(), &endptr);
                    if (tok.c_str() == endptr) {
                        const std::string &policy_name = policy_names.at(policy_vals.size());
                        if (policy_name.find("HASH") != std::string::npos ||
                            policy_name.find("hash") != std::string::npos) {
                            policy_vals.push_back(geopm_crc32_str(tok.c_str()));
                        }
                        else {
                            std::cerr << "Error: " << tok
                                      << " is not a valid floating-point number; "
                                      << "use \"NAN\" to indicate default.\n";
                            err = EINVAL;
                            break;
                        }
                    }
                    else {
                        policy_vals.push_back(val);
                    }
                }
            }
            else if (policy != "none" && policy != "None") {
                std::cerr << "Error: Must specify \"None\" for the parameter option if agent takes no parameters.\n";
                err = EINVAL;
            }
        }
        if (!err) {
            err = geopm_agent_policy_json_partial(agent.c_str(), policy_vals.size(),
                                                  policy_vals.data(),
                                                  sizeof(output_str), output_str);
            if (!err) {
                std::cout << output_str << "\n";
            }
        }
    }

    if (err) {
        geopm_error_message(err, error_str, GEOPMAGENT_STRING_LENGTH);
        std::cerr << "Error: " << error_str << "\n";
    }

    return err;
}
