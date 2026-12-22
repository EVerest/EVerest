// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

/*
 The Persistent Store class is an abstraction layer to store any persistent information
 (such as sessions) for the EvseManager.
*/

#ifndef EVSE_MANAGER_PERSISTENT_STORE_H_
#define EVSE_MANAGER_PERSISTENT_STORE_H_

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#include <everest/util/async/monitor.hpp>

#include <generated/interfaces/kvs/Interface.hpp>

#include "resume_transaction.hpp"
#include "transaction_storage.hpp"

namespace module {

class PersistentStore {
public:
    /// \brief Background writes keep storage round trips off the callers, which hold the charger state machine lock
    enum class Writes {
        Background,
        Immediate
    };
    /// \brief The record is kept in a file of its own in \p directory
    struct FileStorage {
        std::filesystem::path directory;
    };

    /// \brief Keeps the record in the kvs, if one is connected
    PersistentStore(const std::vector<std::unique_ptr<kvsIntf>>& r_store, const std::string& module_id,
                    std::optional<std::string> boot_id = read_boot_id(), Writes writes = Writes::Background);
    /// \brief Keeps the record in a file. A transaction found in the kvs is moved to the file when it is loaded.
    PersistentStore(const std::vector<std::unique_ptr<kvsIntf>>& r_store, const std::string& module_id,
                    const FileStorage& file, std::optional<std::string> boot_id = read_boot_id(),
                    Writes writes = Writes::Background);
    ~PersistentStore();
    PersistentStore(const PersistentStore&) = delete;
    PersistentStore& operator=(const PersistentStore&) = delete;

    /// \brief Wait until all changes are in storage
    void flush();
    /// \brief Wait at most \p timeout until all changes are in storage
    /// \returns false if a change was not stored in time, or if storing the latest change failed
    bool flush(std::chrono::milliseconds timeout);

    /// \brief Store the record of the active transaction, stamped with the current boot ID and time
    void store_transaction(StoredTransaction transaction);
    /// \brief Transaction left over in storage. A legacy plain session ID yields a record with the ID only.
    std::optional<StoredTransaction> get_transaction();
    void clear_session();

    void touch_last_alive();
    /// \brief Add the meter value at the start of the stored transaction
    void set_start_meter_value(const types::powermeter::Powermeter& meter_value);
    /// \brief Add the evcc_id_match_hash() of the EV's EVCCID to the stored transaction. A hash that is already
    /// stored is kept: it identifies the EV that started the transaction.
    void set_evcc_id_hash(const std::string& evcc_id_hash);
    /// \brief Record whether energy transfer of the stored transaction is paused by pause_charging, so that a
    /// resumed transaction stays paused
    void set_paused_externally(bool paused);
    /// \brief Record that a stop of the stored transaction is requested, so that it is not resumed
    void set_stop_requested(types::evse_manager::StopTransactionReason reason);
    void mark_clean_shutdown();
    /// \brief Keep the stored transaction for resumption after an OCPP reset
    /// \param energy_transfer_paused the resumed transaction stays paused by the EVSE
    /// \returns false if there is no stored transaction, or none that can be resumed
    bool mark_resume_after_reset(bool energy_transfer_paused);
    /// \brief Undo mark_resume_after_reset() for a reset that did not take place
    void clear_resume_after_reset();
    /// \brief Applies to the stored transaction and to all transactions stored later in this run
    void set_resumption_policy(const ResumptionPolicy& policy);
    std::optional<ResumptionPolicy> get_resumption_policy();

    const std::optional<std::string>& get_boot_id() const;

private:
    struct PendingWrite {
        // the record, null clears it
        std::optional<nlohmann::json> value;
        bool writing{false};
        bool stop{false};
        bool failed{false};
    };

    PersistentStore(std::unique_ptr<TransactionStorage> storage, std::unique_ptr<TransactionStorage> earlier_storage,
                    std::optional<std::string> boot_id, Writes writes);

    std::optional<StoredTransaction> load_from(TransactionStorage& from);
    /// \brief Removes a record that holds no transaction that could be resumed or finished, so that it is not
    /// read again at every start
    static void discard_unusable_record(TransactionStorage& from, const std::string& reason);
    void write(const StoredTransaction& transaction);
    void write_value(nlohmann::json value);
    /// \returns false if the value could not be stored
    bool store(const nlohmann::json& value);
    void run_writer();

    std::unique_ptr<TransactionStorage> m_storage;
    // where an earlier configuration kept the record
    std::unique_ptr<TransactionStorage> m_earlier_storage;
    // a record in m_earlier_storage could not be cleared yet
    std::atomic<bool> m_earlier_record_left{false};
    bool m_active{false};
    std::optional<std::string> m_boot_id;
    everest::lib::util::monitor<std::optional<StoredTransaction>> m_record;
    // guarded by the lock of m_record
    std::optional<ResumptionPolicy> m_policy;
    // only the latest value is written, as every write replaces the whole record
    everest::lib::util::monitor<PendingWrite> m_pending;
    std::thread m_writer;
};

} // namespace module

#endif // EVSE_MANAGER_PERSISTENT_STORE_H_
