/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */


#include "RegionHintRecommenderImp.hpp"

#include <cmath>
#include <fstream>

#ifdef GEOPM_DEBUG
#include <iostream>
#endif

#include "geopm/json11.hpp"
#include "geopm/Exception.hpp"
#include "geopm/Helper.hpp"

namespace geopm
{
    std::unique_ptr<RegionHintRecommender> RegionHintRecommender::make_unique(const std::string &fmap_path,
                                                                              double min_freq,
                                                                              double max_freq)
    {
        return geopm::make_unique<RegionHintRecommenderImp>(fmap_path, min_freq, max_freq);
    }

    std::shared_ptr<RegionHintRecommender> RegionHintRecommender::make_shared(const std::string &fmap_path,
                                                                              double min_freq,
                                                                              double max_freq)
    {
        return std::make_shared<RegionHintRecommenderImp>(fmap_path, min_freq, max_freq);
    }

    RegionHintRecommenderImp::RegionHintRecommenderImp(const std::string &fmap_path,
                                                       double min_freq,
                                                       double max_freq)
        : m_min_freq(min_freq)
        , m_max_freq(max_freq)
    {
        std::string err;
        std::ifstream ffile(fmap_path);
        if (!ffile.is_open()) {
            throw Exception("RegionHintRecommenderImp::" + std::string(__func__) +
                            ": Unable to open frequency map file: " + fmap_path,
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }

        ffile.seekg(0, std::ios::end);
        const std::streampos length = ffile.tellg();
        ffile.seekg(0, std::ios::beg);

        std::string fbuf;
        fbuf.reserve(length);

        std::getline(ffile, fbuf, '\0');

        const json11::Json fmap_json = json11::Json::parse(fbuf, err);
        
        if (!err.empty()) {
            throw Exception("RegionHintRecommenderImp::" + std::string(__func__) +
                            ": Frequency map file format is incorrect: " + err + ".",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }

        if (fmap_json.is_null() || !fmap_json.is_object()) {
            throw Exception("RegionHintRecommenderImp::" + std::string(__func__) +
                            ": Frequency map file format is incorrect: object expected.",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }

        for (const auto &row : fmap_json.object_items()) {
            if (!row.second.is_array() || row.second.array_items().size() == 0) {
                throw Exception("RegionHintRecommenderImp::" + std::string(__func__) +
                                ": Frequency map file format is incorrect: region keys "
                                "must contain an array of numbers.",
                                GEOPM_ERROR_INVALID, __FILE__, __LINE__);
            }
            m_freq_map[row.first].resize(row.second.array_items().size());
            for (size_t idx = 0; idx < m_freq_map[row.first].size(); ++idx) {
                if (!row.second[idx].is_number()) {
                    throw Exception("RegionHintRecommenderImp::" + std::string(__func__) +
                                    ": Non-numeric value found in frequencies for "
                                    "region: \"" + row.first + "\".",
                                    GEOPM_ERROR_INVALID, __FILE__, __LINE__);
                }
                m_freq_map[row.first][idx] = row.second[idx].number_value();
            }
        }

        if (m_freq_map.empty()) {
            throw Exception("RegionHintRecommenderImp::" + std::string(__func__) +
                            ": Frequency map file must contain a frequency map.",
                            GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
    }

    double RegionHintRecommenderImp::recommend_frequency(const std::map<std::string, double> &nn_output,
                                                         double phi) const {
        for (const auto &kv : nn_output ) {
            if (std::isnan(kv.second)) {
                return NAN;
            }
        }

        double zz = 0;
        double freq = 0;
        for (const auto &[region_name, probability] : nn_output) {
            const size_t phi_idx =
                static_cast<size_t>(std::floor(phi * (m_freq_map.at(region_name).size() - 1)));
            // Converting to GHz to prevent overflow
            freq += exp(probability) * m_freq_map.at(region_name).at(phi_idx);
            zz += exp(probability);
        }
        //If something goes terribly wrong with probabilities, set frequency to max
        if (zz == 0) {
#ifdef GEOPM_DEBUG
            std::cerr << "Warning: <geopm> Unexpected neural net normalization factor of 0.\n";
#endif
            freq = m_max_freq;
        }
        else {
            freq = freq / zz;
        }

        if (std::isnan(freq)) {
            freq = m_max_freq;
        }

        if (freq > m_max_freq) {
            freq = m_max_freq;
        }
        if (freq < m_min_freq) {
            freq = m_min_freq;
        }

        return freq;
    }
}
