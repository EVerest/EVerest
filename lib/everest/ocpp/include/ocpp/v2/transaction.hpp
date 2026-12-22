// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#ifndef OCPP_V2_TRANSACTION_HANDLER_HPP
#define OCPP_V2_TRANSACTION_HANDLER_HPP

#include <ocpp/common/aligned_timer.hpp>
#include <ocpp/v2/ocpp_types.hpp>

namespace ocpp {

namespace v2 {

class DatabaseHandler;

/// \brief Struct that enhances the OCPP Transaction by some meta data and functionality
struct EnhancedTransaction : public Transaction {
    explicit EnhancedTransaction(DatabaseHandler& database_handler, bool database_enabled) :
        database_handler{database_handler}, database_enabled{database_enabled} {
    }
    virtual ~EnhancedTransaction() = default;

    bool id_token_sent = false;
    std::int32_t connector_id = 0;
    std::int32_t seq_no = 0;
    std::optional<float> active_energy_import_start_value;
    DateTime start_time;
    bool check_max_active_import_energy = false;

    /// \brief True if the transaction was restored from the database after a restart and was neither ended nor
    /// resumed since then
    bool restored = false;

    ClockAlignedTimer sampled_tx_updated_meter_values_timer;
    ClockAlignedTimer sampled_tx_ended_meter_values_timer;
    ClockAlignedTimer aligned_tx_updated_meter_values_timer;
    ClockAlignedTimer aligned_tx_ended_meter_values_timer;

    /// @brief Get the current sequence number of the transaction message.
    /// @details This method also increments the sequence number.
    /// @return std::int32_t seq number
    std::int32_t get_seq_no();
    Transaction get_transaction();

    /// @brief Update the charging state of the transaction.
    /// @details Also update the charging state in the database
    /// @param charging_state
    void update_charging_state(const ChargingStateEnum charging_state);

    void set_id_token_sent();

    /// @brief Whether the transaction is kept in the database, so that it can be resumed or ended after a restart
    virtual bool is_stored() const {
        return database_enabled;
    }

    /// @brief Marks a transaction that could not be written to the database
    void set_not_stored() {
        database_enabled = false;
    }

private:
    DatabaseHandler& database_handler;
    bool database_enabled;
};

/// \brief A transaction that was restored from the database after a restart and was neither ended nor resumed yet
struct RestoredTransaction {
    std::int32_t evse_id = 0;
    std::int32_t connector_id = 0;
    std::string transaction_id;
    std::optional<ChargingStateEnum> charging_state;
};
} // namespace v2

} // namespace ocpp

#endif // OCPP_V2_TRANSACTION_HANDLER_HPP
