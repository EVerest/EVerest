// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include <generated/interfaces/kvs/Interface.hpp>

namespace module {

/// \brief Where the record of the active transaction is kept. Errors are reported as exceptions.
class TransactionStorage {
public:
    virtual ~TransactionStorage() = default;
    /// \returns the record (an object), a session ID left by an earlier version (a string), or null if there is none
    virtual nlohmann::json load() = 0;
    virtual void save(const nlohmann::json& record) = 0;
    virtual void clear() = 0;
};

class KvsTransactionStorage : public TransactionStorage {
public:
    KvsTransactionStorage(kvsIntf& kvs, std::string key);
    nlohmann::json load() override;
    void save(const nlohmann::json& record) override;
    void clear() override;

private:
    kvsIntf& m_kvs;
    std::string m_key;
};

/// \brief Keeps the record in a file that only the owner can read. Every write replaces the file atomically and is
/// synced, so that a power cut leaves either the previous or the new record.
class FileTransactionStorage : public TransactionStorage {
public:
    explicit FileTransactionStorage(std::filesystem::path file);
    nlohmann::json load() override;
    void save(const nlohmann::json& record) override;
    void clear() override;

private:
    void sync_directory() const;

    std::filesystem::path m_file;
};

} // namespace module
