/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */


#include "SharedMemoryImp.hpp"

#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <cstring>
#include <cstdint>
#include <glob.h>
#include <pthread.h>

#include <iostream>
#include <sstream>
#include <utility>
#include <algorithm>

#include "geopm_time.h"
#include "geopm/Exception.hpp"
#include "geopm/Helper.hpp"

namespace geopm
{
    void SharedMemory::cleanup_shmem(void)
    {
        std::string pattern = "/geopm-shm-" + std::to_string(getuid()) + "-*";
        pattern = SharedMemoryImp::construct_shm_path(pattern);
        glob_t globbuf;
        const int err = glob(pattern.c_str(), 0, nullptr, &globbuf);
        if (err == 0) {
            for (size_t path_idx = 0; path_idx != globbuf.gl_pathc; ++path_idx) {
                const int unlink_err = ::unlink(globbuf.gl_pathv[path_idx]);
                if (unlink_err != 0) {
#ifdef GEOPM_DEBUG
                    std::cerr << "Warning: <geopm> SharedMemory:cleanup_shmem(): unable to unlink file: " << globbuf.gl_pathv[path_idx] << "\n";
#endif
                }
            }
        }
        globfree(&globbuf);
    }

    /// @brief Size of the lock in memory.
    static constexpr size_t M_LOCK_SIZE = geopm::hardware_destructive_interference_size;
    static_assert(sizeof(pthread_mutex_t) <= M_LOCK_SIZE, "M_LOCK_SIZE not large enough for mutex type");

    static void setup_mutex(pthread_mutex_t *lock)
    {
        pthread_mutexattr_t lock_attr;
        int err = pthread_mutexattr_init(&lock_attr);
        if (err) {
            throw Exception("SharedMemory::setup_mutex(): pthread mutex initialization", GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        err = pthread_mutexattr_settype(&lock_attr, PTHREAD_MUTEX_ERRORCHECK);
        if (err) {
            (void) pthread_mutexattr_destroy(&lock_attr);
            throw Exception("SharedMemory::setup_mutex(): pthread mutex initialization", GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        err = pthread_mutexattr_setpshared(&lock_attr, PTHREAD_PROCESS_SHARED);
        if (err) {
            (void) pthread_mutexattr_destroy(&lock_attr);
            throw Exception("SharedMemory::setup_mutex(): pthread mutex initialization", GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        err = pthread_mutex_init(lock, &lock_attr);
        if (err) {
            (void) pthread_mutexattr_destroy(&lock_attr);
            throw Exception("SharedMemory::setup_mutex(): pthread mutex initialization", GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        err = pthread_mutexattr_destroy(&lock_attr);
        if (err) {
            throw Exception("SharedMemory::setup_mutex(): pthread mutex initialization", GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
    }

    std::unique_ptr<SharedMemory> SharedMemory::make_unique_owner(const std::string &shm_key, size_t size)
    {
        std::unique_ptr<SharedMemoryImp> owner = geopm::make_unique<SharedMemoryImp>();
        owner->create_memory_region(shm_key, size, false);
        return std::unique_ptr<SharedMemory>(std::move(owner));
    }

    std::unique_ptr<SharedMemory> SharedMemory::make_unique_owner_secure(const std::string &shm_key, size_t size)
    {
        std::unique_ptr<SharedMemoryImp> owner = geopm::make_unique<SharedMemoryImp>();
        owner->create_memory_region(shm_key, size, true);
        return std::unique_ptr<SharedMemory>(std::move(owner));
    }

    std::unique_ptr<SharedMemory> SharedMemory::make_unique_user(const std::string &shm_key, unsigned int timeout)
    {
        std::unique_ptr<SharedMemoryImp> user = geopm::make_unique<SharedMemoryImp>();
        user->attach_memory_region(shm_key, timeout);
        return std::unique_ptr<SharedMemory>(std::move(user));
    }

    SharedMemoryImp::SharedMemoryImp()
        : m_size(0)
        , m_ptr(nullptr)
        , m_is_linked(false)
        , m_do_unlink_check(false)
    {

    }

    void SharedMemoryImp::create_memory_region(const std::string &shm_key, size_t size, bool is_secure)
    {
        if (!size) {
            throw Exception("SharedMemoryImp: Cannot create shared memory region of zero size", GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        if (size > SIZE_MAX - M_LOCK_SIZE) {
            throw Exception("SharedMemoryImp: Shared memory region size is too large", GEOPM_ERROR_INVALID, __FILE__, __LINE__);
        }
        m_shm_key = shm_key;
        m_shm_path = construct_shm_path(shm_key);
        const size_t total_size = size + M_LOCK_SIZE;

        // Create with owner-only access and set the mode with fchmod() so the
        // process-wide umask neither applies nor is changed.
        const int shm_id = open(m_shm_path.c_str(),
                                O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                                S_IRUSR | S_IWUSR);
        if (shm_id < 0) {
            std::ostringstream ex_str;
            ex_str << "SharedMemoryImp: Could not open shared memory with key " << m_shm_key;
            throw Exception(ex_str.str(), errno ? errno : GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        const mode_t mode = is_secure ? (S_IRUSR | S_IWUSR) :
                                        (S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP |
                                         S_IROTH | S_IWOTH);
        int err = fchmod(shm_id, mode);
        if (!err) {
            err = ftruncate(shm_id, total_size);
        }
        if (err) {
            const int err_num = errno;
            (void) close(shm_id);
            (void) ::unlink(m_shm_path.c_str());
            std::ostringstream ex_str;
            ex_str << "SharedMemoryImp: Could not set up shared memory file of size " << total_size;
            throw Exception(ex_str.str(), err_num ? err_num : GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        void *ptr = mmap(nullptr, total_size, PROT_READ | PROT_WRITE, MAP_SHARED, shm_id, 0);
        if (ptr == MAP_FAILED) {
            const int err_num = errno;
            (void) close(shm_id);
            (void) ::unlink(m_shm_path.c_str());
            throw Exception("SharedMemoryImp: Could not mmap shared memory region", err_num ? err_num : GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        err = close(shm_id);
        if (err) {
            const int err_num = errno;
            (void) munmap(ptr, total_size);
            (void) ::unlink(m_shm_path.c_str());
            throw Exception("SharedMemoryImp: Could not close shared memory file", err_num ? err_num : GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        m_ptr = ptr;
        m_size = total_size;

        try {
            setup_mutex((pthread_mutex_t*)m_ptr);
        }
        catch (...) {
            (void) ::unlink(m_shm_path.c_str());
            throw;
        }

        m_is_linked = true;
        m_do_unlink_check = false;
    }

    SharedMemoryImp::~SharedMemoryImp()
    {
        if (m_ptr != nullptr) {
            if (munmap(m_ptr, m_size)) {
#ifdef GEOPM_DEBUG
                std::cerr << "Warning: <geopm> SharedMemoryImp: Could not unmap pointer" << std::endl;
#endif
            }
        }
    }

    void SharedMemoryImp::unlink(void)
    {
        // ProfileSampler destructor calls unlink, so don't throw if constructed
        // as owner
        if (m_is_linked) {
            const int err = ::unlink(m_shm_path.c_str());
            if (err && m_do_unlink_check) {
                std::ostringstream tmp_str;
                tmp_str << "SharedMemoryImp::unlink() Call to unlink(" << m_shm_path  << ") failed";
                throw Exception(tmp_str.str(), errno ? errno : GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
            }
            m_is_linked = false;
        }
    }

    void *SharedMemoryImp::pointer(void) const
    {
        return (char*)m_ptr + M_LOCK_SIZE;
    }

    std::string SharedMemoryImp::key(void) const
    {
        return m_shm_key;
    }

    size_t SharedMemoryImp::size(void) const
    {
        return m_size - M_LOCK_SIZE;
    }

    std::unique_ptr<SharedMemoryScopedLock> SharedMemoryImp::get_scoped_lock(void)
    {
        return geopm::make_unique<SharedMemoryScopedLock>((pthread_mutex_t*)m_ptr);
    }

    void SharedMemoryImp::attach_memory_region(const std::string &shm_key, unsigned int timeout)
    {
        m_shm_key = shm_key;
        m_shm_path = construct_shm_path(shm_key);
        m_is_linked = false;

        const int open_flags = O_RDWR | O_NOFOLLOW | O_CLOEXEC;
        int shm_id = -1;
        struct stat stat_struct = {};
        int err = 0;

        if (!timeout) {
            shm_id = open(m_shm_path.c_str(), open_flags, 0);
            if (shm_id < 0) {
                std::ostringstream ex_str;
                ex_str << "SharedMemoryImp: Could not open shared memory with key \""  <<  shm_key << "\"";
                throw Exception(ex_str.str(), errno ? errno : GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
            }
            err = fstat(shm_id, &stat_struct);
            if (err) {
                (void) close(shm_id);
                std::ostringstream ex_str;
                ex_str << "SharedMemoryImp: fstat() error on shared memory with key \"" << shm_key << "\"";
                throw Exception(ex_str.str(), errno ? errno : GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
            }
            if (stat_struct.st_size == 0) {
                (void) close(shm_id);
                throw Exception("SharedMemoryImp: Shared memory cannot be mapped: it is of zero size",
                                GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
            }
        }
        else {
            struct geopm_time_s begin_time;
            geopm_time(&begin_time);
            while (shm_id < 0 && geopm_time_since(&begin_time) < (double)timeout) {
                shm_id = open(m_shm_path.c_str(), open_flags, 0);
            }
            if (shm_id < 0) {
                std::ostringstream ex_str;
                ex_str << "SharedMemoryImp: Could not open shared memory with key \"" << shm_key << "\"";
                throw Exception(ex_str.str(), errno ? errno : GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
            }

            bool does_time_remain = true;
            err = 0;
            while (stat_struct.st_size == 0 && does_time_remain) {
                err = fstat(shm_id, &stat_struct);
                if (err) {
                    stat_struct.st_size = 0;
                }
                does_time_remain = (geopm_time_since(&begin_time) < (double)timeout);
            }
            if (stat_struct.st_size == 0) {
                (void) close(shm_id);
                std::string message;
                if (err != 0) {
                    message = "SharedMemoryImp: Could not open shared memory region, time limit expired";
                }
                else {
                    message = "SharedMemoryImp: Could open shared memory file, but it remained size zero until the timeout expired";
                }
                throw Exception(message, errno ? errno : GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
            }
        }

        if (!S_ISREG(stat_struct.st_mode) ||
            stat_struct.st_size < (off_t)M_LOCK_SIZE) {
            (void) close(shm_id);
            std::ostringstream ex_str;
            ex_str << "SharedMemoryImp: Shared memory with key \"" << shm_key
                   << "\" is not a regular file of at least " << M_LOCK_SIZE << " bytes";
            throw Exception(ex_str.str(), GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        const size_t size = stat_struct.st_size;
        void *ptr = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, shm_id, 0);
        if (ptr == MAP_FAILED) {
            const int err_num = errno;
            (void) close(shm_id);
            throw Exception("SharedMemoryImp: Could not mmap shared memory region", err_num ? err_num : GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        err = close(shm_id);
        if (err) {
            const int err_num = errno;
            (void) munmap(ptr, size);
            throw Exception("SharedMemoryImp: Could not close shared memory file", err_num ? err_num : GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        m_ptr = ptr;
        m_size = size;
        m_is_linked = true;
        m_do_unlink_check = true;
    }

    void SharedMemoryImp::chown(const unsigned int uid, const unsigned int gid) const {
        int err = 0;
        int shm_id = -1;
        if (m_is_linked) {
            shm_id = open(m_shm_path.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0);
        }
        else {
            throw Exception("SharedMemoryImp: Cannot chown shm that has been unlinked.", GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }

        if (shm_id < 0) {
            std::ostringstream ex_str;
            ex_str << "SharedMemoryImp: Could not open shared memory with key \""  <<  m_shm_key << "\"";
            throw Exception(ex_str.str(), errno ? errno : GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }

        err = fchown(shm_id, uid, gid);
        if (err) {
            (void) close(shm_id);
            std::ostringstream ex_str;
            ex_str << "SharedMemoryImp: Could not chown shmem with key (" << m_shm_key
                   << ") to UID (" << std::to_string(uid)
                   << "), GID (" << std::to_string(gid) + ")";
            throw Exception(ex_str.str(), errno ? errno : GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }

        err = close(shm_id);
        if (err) {
            throw Exception("SharedMemoryImp: Could not close shared memory file", errno ? errno : GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
    }

    std::string SharedMemoryImp::construct_shm_path(const std::string &key)
    {
        std::string path;
        if (key.length() > 1 && key[0] == '/' &&
            key.find('/', 1) == std::string::npos) {
            // shmem key

            // pam_systemd/logind enabled?
            const std::string usr_run_dir = "/run/user/" +
                                      std::to_string(getuid());
            if (access(usr_run_dir.c_str(), F_OK) == 0) {
                path = usr_run_dir + key;
            }
            else {
                path = "/dev/shm" + key;
            }
        } else {
            // regular file path
            path = key;
        }

        return path;
    }
}
