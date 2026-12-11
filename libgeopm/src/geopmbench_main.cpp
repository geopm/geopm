/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */


#include <cstdlib>
#include <iostream>
#include <cstdint>
#include <cstring>
#ifdef GEOPM_ENABLE_MPI
#include <mpi.h>
#endif

#include <unistd.h>
#include <algorithm>

#include "geopm_prof.h"
#include "geopm_hint.h"
#include "geopm_error.h"
#include "geopm/Exception.hpp"
#include "GEOPMBenchConfig.hpp"
#include "ModelApplication.hpp"
#include "ModelParse.hpp"

static int main_imp(int argc, char **argv);

int main(int argc, char **argv)
{
    int err = 0;
    try {
        err = main_imp(argc, argv);
    }
    catch (const geopm::Exception &ex) {
        std::cerr << "Error: geopmbench: " << ex.what() << "\n\n";
        err = ex.err_value();
    }
    return err;
}

static int main_imp(int argc, char **argv)
{
    int err = 0;
    int rank = 0;
    int verbosity = 0;
    int do_markup_init = 1;
    uint64_t init_rid = 0;
    const char *config_path = nullptr;
    static const char usage_body[] = "\n"
"    --verbose: Print output from rank zero as every region executes.\n"
"\n"
"    config_file: Path to json file containing loop count and sequence\n"
"                 of regions in each loop.\n"
"\n"
"                 Example configuration json string:\n"
"\n"
"                 {\"loop-count\": 10,\n"
"                  \"region\": [\"sleep\", \"stream\", \"dgemm\", \"stream\", \"all2all\"],\n"
"                  \"big-o\": [1.0, 1.0, 1.0, 1.0, 1.0]}\n"
"\n"
"                 The \"loop-count\" value is an integer that sets the\n"
"                 number of loops executed.  Each time through the loop\n"
"                 the regions listed in the \"region\" array are\n"
"                 executed.  The \"big-o\" array gives double precision\n"
"                 values for each region.  Region names can be one of\n"
"                 the following options:\n"
"\n"
"                 sleep: Executes clock_nanosleep() for big-o seconds.\n"
"\n"
"                 spin: Executes a spin loop for big-o seconds.\n"
"\n"
"                 stream: Executes stream \"triadd\" on a vector with\n"
"                 length proportional to big-o.\n"
"\n"
"                 dgemm: Dense matrix-matrix multiply with floating\n"
"                 point operations proportional to big-o.\n"
"\n"
"                 all2all: All processes send buffers to all other\n"
"                 processes.  The time of this operation is\n"
"                 proportional to big-o.\n"
"\n"
"                 Example configuration json string with imbalance and\n"
"                 progress:\n"
"\n"
"                 {\"loop-count\": 10,\n"
"                  \"region\": [\"sleep\", \"stream-progress\", \"dgemm-imbalance\", \"stream\", \"all2all\"],\n"
"                  \"big-o\": [1.0, 1.0, 1.0, 1.0, 1.0],\n"
"                  \"hostname\": [\"compute-node-3\", \"compute-node-15\"],\n"
"                  \"imbalance\": [0.05, 0.15]}\n"
"\n"
"                 If \"-imbalance\" is appended to any region name in\n"
"                 the configuration file and the \"hostname\" and\n"
"                 \"imbalance\" fields are provided then those\n"
"                 regions will have an injected delay on the hosts\n"
"                 listed.  In the above example a 5% delay on\n"
"                 \"my-compute-node-3\" and a 15% delay on\n"
"                 \"my-compute-node-15\" are injected when executing\n"
"                 the dgemm region.\n"
"\n"
"                 If \"-progress\" is appended to any region name in the\n"
"                 configuration, then progress for the region will be\n"
"                 reported through the geopm_tprof_* API.\n"
"\n"
"\n";

    const int ERROR_HELP = -4096;
#ifdef GEOPM_ENABLE_MPI
    const geopm::GEOPMBenchConfig &config = geopm::geopmbench_config();
    const bool is_mpi_enabled = config.is_mpi_enabled();
    if (is_mpi_enabled) {
        err = MPI_Init(&argc, &argv);
        if (!err) {
            err = MPI_Comm_rank(MPI_COMM_WORLD, &rank);
        }
    }
#endif

    if (!err && argc > 1) {
        if (strncmp(argv[1], "--help", strlen("--help")) == 0 ||
            strncmp(argv[1], "-h", strlen("-h")) == 0) {
            if (!rank) {
                std::cout << "\n"
                          << argv[0] << " -h | --help\n"
                          << "    Print this help message.\n"
                          << "\n"
                          << argv[0] << " [--verbose] [config_file]\n"
                          << usage_body;
            }
            err = ERROR_HELP;
        }
        int offset = 1;
        if (strncmp(argv[1], "--verbose", strlen("--verbose")) == 0) {
            if (!rank) {
                verbosity = 1;
            }
            ++offset;
        }
        if (argc > offset) {
            config_path = argv[offset];
        }
    }

    uint64_t loop_count = 0;
    std::vector<std::string> region_sequence;
    std::vector<double> big_o_sequence;

    if (!err) {
        if (config_path) {
            geopm::model_parse_config(config_path, loop_count, region_sequence, big_o_sequence);
        }
        else {
            // Default values if no configuration is specified
            loop_count = 10;
            region_sequence = {"sleep", "stream", "dgemm", "stream", "all2all"};
            big_o_sequence = {1.0, 1.0, 1.0, 1.0, 1.0};
        }

        if (region_sequence.size() > 0 &&
            std::all_of(region_sequence.cbegin(), region_sequence.cend(),
                        [](const std::string &region) {
                            return (region.find("-unmarked") != std::string::npos);
                        })) {
            do_markup_init = 0;
        }
    }

    if (!err && do_markup_init == 1) {
        err = geopm_prof_region("model-init", GEOPM_REGION_HINT_UNKNOWN, &init_rid);
    }
    if (!err && do_markup_init == 1) {
        err = geopm_prof_enter(init_rid);
    }
    if (!err) {
        // Do application initialization
        geopm::ModelApplication app(loop_count, region_sequence, big_o_sequence, verbosity, rank);
        if (do_markup_init == 1) {
            err = geopm_prof_exit(init_rid);
        }
        if (!err) {
            sleep(5);
            // Run application
            app.run();
        }
    }

    if (err == ERROR_HELP) {
        err = 0;
    }

    if (err) {
        char err_msg[GEOPM_MESSAGE_MAX] = {};
        geopm_error_message(err, err_msg, GEOPM_MESSAGE_MAX);
        std::cerr << "ERROR: " << argv[0] << ": " << err_msg << std::endl;
    }

#ifdef GEOPM_ENABLE_MPI
    if (is_mpi_enabled) {
        const int err_fin = MPI_Finalize();
        err = err ? err : err_fin;
    }
#endif

    return err;
}
