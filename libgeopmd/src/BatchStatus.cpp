/*
 * Copyright (c) 2015 - 2026 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */


#include "BatchStatus.hpp"
#include "POSIXSignal.hpp"

#include "geopm/Exception.hpp"
#include "geopm/Helper.hpp"

#include <cerrno>
#include <sstream>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>

namespace geopm
{
    /********************************
     * Members of class BatchStatus *
     ********************************/

    std::unique_ptr<BatchStatus>
    BatchStatus::make_unique_server(int client_pid,
                                    const std::string &server_key)
    {
        // calling the server constructor
        return geopm::make_unique<BatchStatusServer>(client_pid, server_key);
    }

    std::unique_ptr<BatchStatus>
    BatchStatus::make_unique_client(const std::string &server_key)
    {
        // calling the client constructor
        return geopm::make_unique<BatchStatusClient>(server_key);
    }

    /***********************************
     * Members of class BatchStatusImp *
     ***********************************/

    BatchStatusImp::BatchStatusImp(int read_fd, int write_fd)
        : m_read_fd{read_fd}
        , m_write_fd{write_fd}
    {
    }

    void BatchStatusImp::send_message(char msg)
    {
        open_fifo();
        const ssize_t ret = write(m_write_fd, &msg, sizeof(char));
        check_return((int)ret, "write(2)");
        if (ret != static_cast<ssize_t>(sizeof(char))) {
            throw Exception("BatchStatusImp::send_message(): Incomplete write to FIFO",
                            GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
    }

    char BatchStatusImp::receive_message(void)
    {
        open_fifo();
        char result = '\0';
        const ssize_t ret = read(m_read_fd, &result, sizeof(char));
        check_return((int)ret, "read(2)");
        if (ret == 0) {
            throw Exception("BatchStatusImp::receive_message(): FIFO was closed by the other process",
                            GEOPM_ERROR_RUNTIME, __FILE__, __LINE__);
        }
        return result;
    }

    void BatchStatusImp::receive_message(char expect)
    {
        open_fifo();
        const char actual = receive_message();
        if (actual != expect) {
            std::ostringstream error_message;
            error_message << "BatchStatusImp::receive_message(): "
                          << "Expected message: \"" << expect
                          << "\" but received \"" <<   actual << "\"";
            throw Exception(error_message.str(), GEOPM_ERROR_RUNTIME,
                            __FILE__, __LINE__);
        }
    }

    void BatchStatusImp::check_return(int ret, const std::string &func_name)
    {
        if (ret == -1) {
            throw Exception("BatchStatusImp: System call failed: " + func_name,
                            errno ? errno : GEOPM_ERROR_RUNTIME,
                            __FILE__, __LINE__);
        }
    }

    /**************************************
     * Members of class BatchStatusServer *
     **************************************/

    // The constructor which is called by the server.
    BatchStatusServer::BatchStatusServer(int client_pid,
                                         const std::string &server_key)
        : BatchStatusServer(client_pid, server_key, M_DEFAULT_FIFO_PREFIX)
    {
    }

    BatchStatusServer::BatchStatusServer(int client_pid,
                                         const std::string &server_key,
                                         const std::string &fifo_prefix)
        : BatchStatusImp(-1, -1)
        , m_read_fifo_path(fifo_prefix + server_key + "-in")
        , m_write_fifo_path(fifo_prefix + server_key + "-out")
    {
        // The server first creates the fifo in the file system.
        check_return(
            mkfifo(m_read_fifo_path.c_str(), S_IRUSR | S_IWUSR),
            "mkfifo(3)"
        );
        bool is_write_fifo_created = false;
        try {
            check_return(
                mkfifo(m_write_fifo_path.c_str(), S_IRUSR | S_IWUSR),
                "mkfifo(3)"
            );
            is_write_fifo_created = true;

            // Then the server grants the client ownership of the fifo.
            const int uid = pid_to_uid(client_pid);
            const int gid = pid_to_gid(client_pid);
            check_return(
                chown(m_read_fifo_path.c_str(), uid, gid),
                "chown(2)"
            );
            check_return(
                chown(m_write_fifo_path.c_str(), uid, gid),
                "chown(2)"
            );
        }
        catch (...) {
            (void)unlink(m_read_fifo_path.c_str());
            if (is_write_fifo_created) {
                (void)unlink(m_write_fifo_path.c_str());
            }
            throw;
        }
    }

    BatchStatusServer::~BatchStatusServer()
    {
        if (m_read_fd != -1) {
            (void)close(m_read_fd);
        }
        if (m_write_fd != -1) {
            (void)close(m_write_fd);
        }

        (void)unlink(m_read_fifo_path.c_str());
        (void)unlink(m_write_fifo_path.c_str());
    }

    void BatchStatusServer::open_fifo(void)
    {
        if (m_read_fd == -1 || m_write_fd == -1) {
            if (m_write_fd == -1) {
                m_write_fd = open(m_write_fifo_path.c_str(), O_WRONLY | O_NOFOLLOW | O_CLOEXEC);
                check_return(m_write_fd, "open(2)");
            }
            m_read_fd = open(m_read_fifo_path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
            check_return(m_read_fd, "open(2)");

            check_return(unlink(m_read_fifo_path.c_str()),  "unlink(2)");
            check_return(unlink(m_write_fifo_path.c_str()), "unlink(2)");
        }
    }

    /**************************************
     * Members of class BatchStatusClient *
     **************************************/

    // The constructor which is called by the client.
    BatchStatusClient::BatchStatusClient(const std::string &server_key)
        : BatchStatusClient(server_key, M_DEFAULT_FIFO_PREFIX)
    {
    }

    BatchStatusClient::BatchStatusClient(const std::string &server_key,
                                         const std::string &fifo_prefix)
        : BatchStatusImp(-1, -1)
        , m_read_fifo_path(fifo_prefix +  server_key + "-out")
        , m_write_fifo_path(fifo_prefix + server_key + "-in" )
    {
        // Assume that the server itself will make the fifo.
    }

    BatchStatusClient::~BatchStatusClient()
    {
        if (m_write_fd != -1) {
            (void)close(m_write_fd);
        }
        if (m_read_fd != -1) {
            (void)close(m_read_fd);
        }
    }

    void BatchStatusClient::open_fifo(void)
    {
        if (m_read_fd == -1 || m_write_fd == -1) {
            if (m_read_fd == -1) {
                m_read_fd = open(m_read_fifo_path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
                check_return(m_read_fd, "open(2)");
            }
            m_write_fd = open(m_write_fifo_path.c_str(), O_WRONLY | O_NOFOLLOW | O_CLOEXEC);
            check_return(m_write_fd, "open(2)");
        }
    }
}
