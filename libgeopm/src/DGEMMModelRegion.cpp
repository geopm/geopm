/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "DGEMMModelRegion.hpp"

#include <iostream>
#include <cmath>
#include <utility>

#include "geopm_prof.h"
#include "geopm_hint.h"
#include "geopm/Exception.hpp"
#include "geopm/Profile.hpp"
#include "geopm/Helper.hpp"

#ifdef GEOPM_ENABLE_MKL
#include <mkl.h>
#elif defined(GEOPM_ENABLE_OPENBLAS)
#include <f77blas.h>
static inline
void dgemm(const char *transa, const char *transb, const int *M,
           const int *N, const int *K, const double *alpha,
           double *A, const int *LDA, double *B,
           const int *LDB, const double *beta, double *C, const int *LDC)
{
    char ta = *transa;
    char tb = *transb;
    int m = *M;
    int n = *N;
    int k = *K;
    double a = *alpha;
    int lda = *LDA;
    int ldb = *LDB;
    double b = *beta;
    int ldc = *LDC;
    dgemm_(&ta, &tb, &m, &n, &k, &a, A, &lda, B, &ldb, &b, C, &ldc);
}
#else
// Terrible DGEMM implementation should only be used if there is no
// BLAS support.  Build assumes that the Intel(R) Math Kernel Library
// is the only provider of BLAS.
static inline
void dgemm(const char *transa, const char *transb, const int *M,
           const int *N, const int *K, const double *alpha,
           const double *A, const int *LDA, const double *B,
           const int *LDB, const double *beta, double *C, const int *LDC)
{
#ifdef GEOPM_ENABLE_OMPT
#pragma omp parallel for
#endif
    for (int i = 0; i < *M; ++i) {
        for (int j = 0; j < *N; ++j) {
            C[i * *LDC + j] = 0;
            for (int k = 0; k < *K; ++k) {
                C[i * *LDC + j] += A[i * *LDA + j] * B[j * *LDB + k];
            }
        }
    }
}
#endif

namespace geopm
{
    DGEMMModelRegion::DGEMMModelRegion(double big_o_in,
                                       int verbosity,
                                       bool do_imbalance,
                                       bool do_progress,
                                       bool do_unmarked)
        : ModelRegion(verbosity)
        , m_matrix_m_size(4096) // Matrix sizing chosen to
        , m_matrix_n_size(1024) // consume high  power without
        , m_matrix_k_size(2048) // running for too long.
        , m_pad_size(geopm::hardware_destructive_interference_size) // Pad to avoid false sharing
        , m_num_warmup(4) // Do 4 preliminary runs to "warm up the cache"
    {
        m_name = "dgemm";
        m_do_imbalance = do_imbalance;
        m_do_progress = do_progress;
        m_do_unmarked = do_unmarked;
        ModelRegion::region(GEOPM_REGION_HINT_COMPUTE);
        big_o(big_o_in);
        warmup();
    }

    DGEMMModelRegion::~DGEMMModelRegion()
    {
        cleanup();
    }

    void DGEMMModelRegion::cleanup(void)
    {
        m_matrix_a.reset();
        m_matrix_b.reset();
        m_matrix_c.reset();
    }

    void DGEMMModelRegion::num_progress_updates(double big_o_in)
    {
        m_num_progress_updates = (uint64_t)(100.0 * big_o_in);
        if (m_num_progress_updates == 0) {
            m_num_progress_updates = 1;
        }
        (void)geopm_tprof_init(m_num_progress_updates);
    }

    void DGEMMModelRegion::big_o(double big_o_in)
    {
        if (m_big_o && m_big_o != big_o_in) {
            cleanup();
        }
        geopm_prof_region("geopm_dgemm_model_region_startup", GEOPM_REGION_HINT_IGNORE, &m_start_rid);
        geopm_prof_enter(m_start_rid);

        num_progress_updates(big_o_in);

        if (big_o_in && m_big_o != big_o_in) {
            // Allocate A: M x K
            const size_t num_elem_a = (m_matrix_m_size + m_pad_size) * m_matrix_k_size;
            auto matrix_a = make_aligned_buffer<double>(
                num_elem_a, m_pad_size, "DGEMMModelRegion::big_o()");
#ifdef GEOPM_ENABLE_OMPT
#pragma omp parallel for
#endif
            for (size_t i = 0; i < num_elem_a; ++i) {
                matrix_a[i] = 2.0 * i;
            }
            // Allocate B: K x N
            const size_t num_elem_b = (m_matrix_k_size + m_pad_size) * m_matrix_n_size;
            auto matrix_b = make_aligned_buffer<double>(
                num_elem_b, m_pad_size, "DGEMMModelRegion::big_o()");
#ifdef GEOPM_ENABLE_OMPT
#pragma omp parallel for
#endif
            for (size_t i = 0; i < num_elem_b; ++i) {
                matrix_b[i] = 3.0 * i;
            }
            // Allocate C: M x N
            const size_t num_elem_c = (m_matrix_m_size + m_pad_size) * m_matrix_n_size;
            auto matrix_c = make_aligned_buffer<double>(
                num_elem_c, m_pad_size, "DGEMMModelRegion::big_o()");
            m_matrix_a = std::move(matrix_a);
            m_matrix_b = std::move(matrix_b);
            m_matrix_c = std::move(matrix_c);
        }
        m_big_o = big_o_in;
        geopm_prof_exit(m_start_rid);
    }

    void DGEMMModelRegion::warmup(void)
    {
        geopm_prof_enter(m_start_rid);
        for (int warmup_idx = 0; warmup_idx != m_num_warmup; ++warmup_idx) {
            run();
        }
        geopm_prof_exit(m_start_rid);
    }

    void DGEMMModelRegion::run(void)
    {
        // DGEMM: C = alpha*A*B + beta*C
        // A: M x K, B: K x N, C: M x N
        const int M = m_matrix_m_size;
        const int N = m_matrix_n_size;
        const int K = m_matrix_k_size;
        const int LDA = m_matrix_m_size + m_pad_size / sizeof(double); // leading dimension of A: M
        const int LDB = m_matrix_k_size + m_pad_size / sizeof(double); // leading dimension of B: K
        const int LDC = m_matrix_m_size + m_pad_size / sizeof(double); // leading dimension of C: M
        const double alpha = 2.0;
        const double beta = 3.0;
        const char transa = 'n';
        const char transb = 'n';
        if (m_big_o != 0.0) {
            if (m_verbosity) {
                std::cout << "Executing DGEMM (M=" << m_matrix_m_size
                          << ", N=" << m_matrix_n_size
                          << ", K=" << m_matrix_k_size << ")" << std::endl;
            }
            ModelRegion::region_enter();
            for (uint64_t i = 0; i < m_num_progress_updates; ++i) {
                ModelRegion::loop_enter(i);

                dgemm(&transa, &transb, &M, &N, &K, &alpha, m_matrix_a.get(), &LDA,
                      m_matrix_b.get(), &LDB, &beta, m_matrix_c.get(), &LDC);

                ModelRegion::loop_exit();
            }
            ModelRegion::region_exit();
        }
    }
}
