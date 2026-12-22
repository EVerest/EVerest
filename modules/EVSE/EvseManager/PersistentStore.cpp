// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "PersistentStore.hpp"

#include <everest/logging.hpp>
#include <utils/date.hpp>

namespace module {

namespace {

std::unique_ptr<TransactionStorage> kvs_storage(const std::vector<std::unique_ptr<kvsIntf>>& r_store,
                                                const std::string& module_id) {
    if (r_store.empty()) {
        return nullptr;
    }
    return std::make_unique<KvsTransactionStorage>(*r_store[0], module_id + "_session");
}

} // namespace

PersistentStore::PersistentStore(const std::vector<std::unique_ptr<kvsIntf>>& r_store, const std::string& module_id,
                                 std::optional<std::string> boot_id, Writes writes) :
    PersistentStore(kvs_storage(r_store, module_id), nullptr, std::move(boot_id), writes) {
}

PersistentStore::PersistentStore(const std::vector<std::unique_ptr<kvsIntf>>& r_store, const std::string& module_id,
                                 const FileStorage& file, std::optional<std::string> boot_id, Writes writes) :
    PersistentStore(std::make_unique<FileTransactionStorage>(file.directory / (module_id + "_session.json")),
                    kvs_storage(r_store, module_id), std::move(boot_id), writes) {
}

PersistentStore::PersistentStore(std::unique_ptr<TransactionStorage> _storage,
                                 std::unique_ptr<TransactionStorage> _earlier_storage,
                                 std::optional<std::string> _boot_id, Writes writes) :
    m_storage(std::move(_storage)),
    m_earlier_storage(std::move(_earlier_storage)),
    m_active(m_storage != nullptr),
    m_boot_id(std::move(_boot_id)) {
    if (m_active and writes == Writes::Background) {
        m_writer = std::thread([this]() { run_writer(); });
    }
}

PersistentStore::~PersistentStore() {
    if (m_writer.joinable()) {
        m_pending.handle()->stop = true;
        m_pending.notify_all();
        m_writer.join();
    }
}

void PersistentStore::flush() {
    if (not m_writer.joinable()) {
        return;
    }
    auto handle = m_pending.handle();
    handle.wait([&handle]() { return not handle->value.has_value() and not handle->writing; });
}

bool PersistentStore::flush(std::chrono::milliseconds timeout) {
    if (not m_writer.joinable()) {
        return not m_pending.handle()->failed;
    }
    auto handle = m_pending.handle();
    return handle.wait_for([&handle]() { return not handle->value.has_value() and not handle->writing; }, timeout) and
           not handle->failed;
}

void PersistentStore::run_writer() {
    while (true) {
        nlohmann::json value;
        {
            auto handle = m_pending.handle();
            handle.wait([&handle]() { return handle->value.has_value() or handle->stop; });
            if (not handle->value.has_value()) {
                return;
            }
            value = std::move(handle->value.value());
            handle->value.reset();
            handle->writing = true;
        }
        const bool stored = store(value);
        {
            auto handle = m_pending.handle();
            handle->writing = false;
            handle->failed = not stored;
        }
        m_pending.notify_all();
    }
}

void PersistentStore::store_transaction(StoredTransaction transaction) {
    if (not m_active) {
        return;
    }
    transaction.boot_id = m_boot_id;
    transaction.clean_shutdown = false;
    transaction.resume_after_reset = false;
    transaction.energy_transfer_paused = false;
    transaction.last_alive = Everest::Date::to_rfc3339(date::utc_clock::now());
    auto handle = m_record.handle();
    if (m_policy.has_value()) {
        apply_resumption_policy(transaction, m_policy.value());
    }
    write(transaction);
    *handle = std::move(transaction);
}

void PersistentStore::clear_session() {
    if (not m_active) {
        return;
    }
    auto handle = m_record.handle();
    (*handle).reset();
    write_value(nullptr);
}

std::optional<StoredTransaction> PersistentStore::get_transaction() {
    if (not m_active) {
        return std::nullopt;
    }
    flush();
    auto loaded = load_from(*m_storage);
    if (m_earlier_storage != nullptr) {
        auto earlier = load_from(*m_earlier_storage);
        if (earlier.has_value()) {
            // cleared also when the file holds the record, so that it cannot be loaded again once that ends
            m_earlier_record_left = true;
            try {
                if (not loaded.has_value()) {
                    loaded = std::move(earlier);
                    m_storage->save(nlohmann::json(loaded.value()));
                }
                m_earlier_storage->clear();
                m_earlier_record_left = false;
            } catch (const std::exception& e) {
                EVLOG_warning << "Could not move the stored transaction from the kvs: " << e.what();
            }
        }
    }
    *m_record.handle() = loaded;
    return loaded;
}

std::optional<StoredTransaction> PersistentStore::load_from(TransactionStorage& from) {
    nlohmann::json value;
    try {
        value = from.load();
    } catch (const nlohmann::json::exception& e) {
        discard_unusable_record(from, e.what());
        return std::nullopt;
    } catch (const std::exception& e) {
        // the storage did not answer; what it holds is not known
        EVLOG_warning << "Could not load the stored transaction: " << e.what();
        return std::nullopt;
    }
    if (value.is_null()) {
        return std::nullopt;
    }
    if (value.is_string()) {
        const auto session_uuid = value.get<std::string>();
        if (session_uuid.empty()) {
            return std::nullopt;
        }
        StoredTransaction legacy;
        legacy.session_uuid = session_uuid;
        return legacy;
    }
    if (not value.is_object()) {
        discard_unusable_record(from, "it is neither an object nor a session ID");
        return std::nullopt;
    }
    try {
        auto stored = value.get<StoredTransaction>();
        if (stored.session_uuid.empty()) {
            discard_unusable_record(from, "it has no session ID");
            return std::nullopt;
        }
        return stored;
    } catch (const std::exception& e) {
        // e.g. written by another version: the transaction is still finished, but not resumed
        const auto session_uuid = value.value("session_uuid", nlohmann::json{});
        if (not session_uuid.is_string() or session_uuid.get<std::string>().empty()) {
            discard_unusable_record(from, e.what());
            return std::nullopt;
        }
        EVLOG_warning << "Only the session ID of the stored transaction could be loaded: " << e.what();
        StoredTransaction partial;
        partial.session_uuid = session_uuid.get<std::string>();
        return partial;
    }
}

void PersistentStore::discard_unusable_record(TransactionStorage& from, const std::string& reason) {
    EVLOG_warning << "Removing the stored transaction, it cannot be used: " << reason;
    try {
        from.clear();
    } catch (const std::exception& e) {
        EVLOG_warning << "Could not remove the stored transaction: " << e.what();
    }
}

void PersistentStore::touch_last_alive() {
    auto handle = m_record.handle();
    if (not m_active or not(*handle).has_value()) {
        return;
    }
    (*handle).value().last_alive = Everest::Date::to_rfc3339(date::utc_clock::now());
    write((*handle).value());
}

void PersistentStore::set_start_meter_value(const types::powermeter::Powermeter& meter_value) {
    auto handle = m_record.handle();
    if (not m_active or not(*handle).has_value()) {
        return;
    }
    (*handle).value().start_meter_value = meter_value;
    write((*handle).value());
}

void PersistentStore::set_evcc_id_hash(const std::string& evcc_id_hash) {
    auto handle = m_record.handle();
    if (not m_active or not(*handle).has_value() or (*handle).value().evcc_id_hash == evcc_id_hash) {
        return;
    }
    (*handle).value().evcc_id_hash = evcc_id_hash;
    write((*handle).value());
}

void PersistentStore::set_paused_externally(bool paused) {
    auto handle = m_record.handle();
    if (not m_active or not(*handle).has_value() or (*handle).value().paused_externally == paused) {
        return;
    }
    (*handle).value().paused_externally = paused;
    write((*handle).value());
}

void PersistentStore::set_stop_requested(types::evse_manager::StopTransactionReason reason) {
    auto handle = m_record.handle();
    if (not m_active or not(*handle).has_value() or (*handle).value().stop_requested == reason) {
        return;
    }
    (*handle).value().stop_requested = reason;
    (*handle).value().last_alive = Everest::Date::to_rfc3339(date::utc_clock::now());
    write((*handle).value());
}

void PersistentStore::mark_clean_shutdown() {
    auto handle = m_record.handle();
    if (not m_active or not(*handle).has_value()) {
        return;
    }
    (*handle).value().clean_shutdown = true;
    write((*handle).value());
}

bool PersistentStore::mark_resume_after_reset(bool energy_transfer_paused) {
    auto handle = m_record.handle();
    // without the id token it would not be resumed
    if (not m_active or not(*handle).has_value() or not(*handle).value().id_token.has_value()) {
        return false;
    }
    (*handle).value().resume_after_reset = true;
    (*handle).value().energy_transfer_paused = energy_transfer_paused;
    (*handle).value().last_alive = Everest::Date::to_rfc3339(date::utc_clock::now());
    write((*handle).value());
    return true;
}

void PersistentStore::clear_resume_after_reset() {
    auto handle = m_record.handle();
    if (not m_active or not(*handle).has_value() or not(*handle).value().resume_after_reset) {
        return;
    }
    (*handle).value().resume_after_reset = false;
    (*handle).value().energy_transfer_paused = false;
    write((*handle).value());
}

void PersistentStore::set_resumption_policy(const ResumptionPolicy& new_policy) {
    auto handle = m_record.handle();
    m_policy = new_policy;
    if (not m_active or not(*handle).has_value()) {
        return;
    }
    apply_resumption_policy((*handle).value(), new_policy);
    write((*handle).value());
}

std::optional<ResumptionPolicy> PersistentStore::get_resumption_policy() {
    auto handle = m_record.handle();
    return m_policy;
}

const std::optional<std::string>& PersistentStore::get_boot_id() const {
    return m_boot_id;
}

void PersistentStore::write(const StoredTransaction& transaction) {
    write_value(nlohmann::json(transaction));
}

// Called with the record locked, so that writes reach the queue in the order of the changes
void PersistentStore::write_value(nlohmann::json value) {
    if (not m_writer.joinable()) {
        const bool stored = store(value);
        m_pending.handle()->failed = not stored;
        return;
    }
    m_pending.handle()->value = std::move(value);
    m_pending.notify_all();
}

bool PersistentStore::store(const nlohmann::json& value) {
    try {
        if (value.is_null()) {
            m_storage->clear();
        } else {
            m_storage->save(value);
        }
    } catch (const std::exception& e) {
        EVLOG_warning << "Could not store the transaction: " << e.what();
        return false;
    }
    if (value.is_null() and m_earlier_record_left) {
        try {
            m_earlier_storage->clear();
            m_earlier_record_left = false;
        } catch (const std::exception& e) {
            EVLOG_warning << "Could not remove the transaction left in the kvs: " << e.what();
        }
    }
    return true;
}

} // namespace module
