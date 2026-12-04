// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "transaction_storage.hpp"

#include <cerrno>
#include <fstream>
#include <stdexcept>
#include <system_error>
#include <variant>

#include <fcntl.h>
#include <unistd.h>

namespace module {

namespace {

std::system_error system_error(const std::string& what) {
    return std::system_error(errno, std::generic_category(), what);
}

class FileDescriptor {
public:
    explicit FileDescriptor(int fd) : m_fd(fd) {
    }
    ~FileDescriptor() {
        if (m_fd >= 0) {
            ::close(m_fd);
        }
    }
    FileDescriptor(const FileDescriptor&) = delete;
    FileDescriptor& operator=(const FileDescriptor&) = delete;

    int get() const {
        return m_fd;
    }
    /// \returns false if close() failed, which can report a failed write
    bool close() {
        const auto result = ::close(m_fd);
        m_fd = -1;
        return result == 0;
    }

private:
    int m_fd;
};

void write_all(int fd, const std::string& data, const std::filesystem::path& path) {
    std::size_t written = 0;
    while (written < data.size()) {
        const auto result = ::write(fd, data.data() + written, data.size() - written);
        if (result < 0) {
            if (errno == EINTR) {
                continue;
            }
            throw system_error("Could not write " + path.string());
        }
        written += static_cast<std::size_t>(result);
    }
}

} // namespace

KvsTransactionStorage::KvsTransactionStorage(kvsIntf& kvs, std::string key) : m_kvs(kvs), m_key(std::move(key)) {
}

nlohmann::json KvsTransactionStorage::load() {
    const auto value = m_kvs.call_load(m_key);
    if (std::holds_alternative<std::string>(value)) {
        return std::get<std::string>(value);
    }
    if (std::holds_alternative<Object>(value)) {
        return std::get<Object>(value);
    }
    return nullptr;
}

void KvsTransactionStorage::save(const nlohmann::json& record) {
    m_kvs.call_store(m_key, record.get<Object>());
}

void KvsTransactionStorage::clear() {
    m_kvs.call_store(m_key, std::string{});
}

FileTransactionStorage::FileTransactionStorage(std::filesystem::path file) : m_file(std::move(file)) {
}

nlohmann::json FileTransactionStorage::load() {
    std::ifstream in(m_file);
    if (not in.is_open()) {
        if (not std::filesystem::exists(m_file)) {
            return nullptr;
        }
        throw std::runtime_error("Could not open " + m_file.string());
    }
    return nlohmann::json::parse(in);
}

void FileTransactionStorage::save(const nlohmann::json& record) {
    std::filesystem::create_directories(m_file.parent_path());
    auto temporary = m_file;
    temporary += ".tmp";

    FileDescriptor fd(::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600));
    if (fd.get() < 0) {
        throw system_error("Could not create " + temporary.string());
    }
    write_all(fd.get(), record.dump(), temporary);
    if (::fsync(fd.get()) != 0) {
        throw system_error("Could not sync " + temporary.string());
    }
    if (not fd.close()) {
        throw system_error("Could not close " + temporary.string());
    }
    if (::rename(temporary.c_str(), m_file.c_str()) != 0) {
        throw system_error("Could not replace " + m_file.string());
    }
    sync_directory();
}

void FileTransactionStorage::clear() {
    std::error_code error;
    if (std::filesystem::remove(m_file, error)) {
        sync_directory();
    } else if (error) {
        throw std::system_error(error, "Could not remove " + m_file.string());
    }
}

// makes the rename or removal itself durable
void FileTransactionStorage::sync_directory() const {
    FileDescriptor directory(::open(m_file.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (directory.get() < 0 or ::fsync(directory.get()) != 0) {
        throw system_error("Could not sync " + m_file.parent_path().string());
    }
}

} // namespace module
