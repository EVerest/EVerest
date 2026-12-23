// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <functional>
#include <map>
#include <memory>

#include <ocpp/v2/average_meter_values.hpp>
#include <ocpp/v2/component_state_manager.hpp>
#include <ocpp/v2/connector.hpp>
#include <ocpp/v2/database_handler.hpp>
#include <ocpp/v2/device_model_abstract.hpp>
#include <ocpp/v2/ocpp_types.hpp>
#include <ocpp/v2/transaction.hpp>

namespace ocpp {
namespace v2 {

enum class CurrentPhaseType {
    AC,
    DC,
    Unknown,
};

class EvseInterface {
public:
    virtual ~EvseInterface() = default;

    /// \brief Return the evse_id of this EVSE
    /// \return
    virtual std::int32_t get_id() const = 0;

    /// \brief Returns the number of connectors of this EVSE
    /// \return
    virtual std::uint32_t get_number_of_connectors() const = 0;

    ///
    /// \brief Check if the given connector type exists on this evse.
    /// \param connector_type   The connector type to check.
    /// \return True if connector type is unknown or this evse has the given connector type.
    ///
    virtual bool does_connector_exist(CiString<20> connector_type) const = 0;

    ///
    /// \brief Get connector status.
    ///
    /// This will search if there is a connector on this evse with status 'Available'. It will search through all
    /// connectors, optionally filtering by connector type, and return on the first connector that is 'Available'. If
    /// there is no 'Available' connector, it will return the status of the last found connector with the given
    /// connector type.
    ///
    /// \param connector_type   The connector type to filter on (optional).
    /// \return Connector status. If connector type is given and does not exist, std::nullopt.
    ///
    virtual std::optional<ConnectorStatusEnum> get_connector_status(std::optional<CiString<20>> connector_type) = 0;

    /// \brief Opens a new transaction
    /// \param transaction_id id of the transaction
    /// \param connector_id id of the connector
    /// \param timestamp timestamp of the start of the transaction
    /// \param meter_start start meter value of the transaction
    /// \param id_token id_token with which the transaction was authorized / started
    /// \param group_id_token optional group id_token
    /// \param reservation optional reservation_id if evse was reserved
    /// \param sampled_data_tx_updated_interval Interval between sampling of metering (or other) data, intended to
    /// be transmitted via TransactionEventRequest (eventType = Updated) messages
    virtual void open_transaction(const std::string& transaction_id, const std::int32_t connector_id,
                                  const DateTime& timestamp, const MeterValue& meter_start,
                                  const std::optional<IdToken>& id_token, const std::optional<IdToken>& group_id_token,
                                  const std::optional<std::int32_t> reservation_id,
                                  const ChargingStateEnum charging_state) = 0;

    /// \brief Closes the transaction on this evse by adding the given \p timestamp \p meter_stop and \p reason .
    /// \param timestamp
    /// \param meter_stop
    /// \param reason
    virtual void close_transaction(const DateTime& timestamp, const MeterValue& meter_stop,
                                   const ReasonEnum& reason) = 0;

    /// \brief Resumes the transaction that was restored from the database after a restart (OCPP 2.1 E17): it is no
    /// longer marked as restored, gets the given \p charging_state and its metering timers start.
    /// \param charging_state the charging state the transaction is resumed in
    /// \return true if a restored transaction was resumed, false if this evse has no restored transaction
    virtual bool resume_transaction(const ChargingStateEnum charging_state) = 0;

    /// \brief Start checking if the max energy on invalid id has exceeded.
    ///        Will call pause_charging_callback when that happens.
    virtual void start_checking_max_energy_on_invalid_id() = 0;

    /// \brief Indicates if a transaction is active at this evse
    /// \return
    virtual bool has_active_transaction() const = 0;

    /// \brief Indicates if a transaction is active at this evse at the given \p connector_id
    /// \param connector_id id of the connector of the evse
    /// \return
    virtual bool has_active_transaction(const std::int32_t connector_id) const = 0;

    /// \brief Releases the reference of the transaction on this evse
    virtual void release_transaction() = 0;

    /// \brief Returns a pointer to the EnhancedTransaction of this evse
    /// \return pointer to transaction (nullptr if no transaction is active)
    virtual std::unique_ptr<EnhancedTransaction>& get_transaction() = 0;

    /// \brief Submits the given \p event to the state machine controller of the connector with the given
    /// \p connector_id
    /// \param connector_id id of the connector of the evse
    /// \param event
    virtual void submit_event(const std::int32_t connector_id, ConnectorEvent event) = 0;

    /// \brief Event handler that should be called when a new meter_value for this evse is present
    /// \param meter_value
    virtual void on_meter_value(const MeterValue& meter_value) = 0;

    /// \brief Returns the last present meter value for this evse
    /// \return
    virtual MeterValue get_meter_value() = 0;

    /// @brief Return the idle meter values for this evse
    /// \return MeterValue type
    virtual MeterValue get_idle_meter_value() = 0;

    /// @brief Clear the idle meter values for this evse
    virtual void clear_idle_meter_values() = 0;

    /// \brief Returns a pointer to the connector with ID \param connector_id in this EVSE.
    virtual Connector* get_connector(std::int32_t connector_id) const = 0;

    /// \brief Gets the effective Operative/Inoperative status of this EVSE
    virtual OperationalStatusEnum get_effective_operational_status() = 0;

    /// \brief Switches the operative status of the EVSE
    /// \param new_status The operative status to switch to
    /// \param persist True the updated operative state should be persisted
    virtual void set_evse_operative_status(OperationalStatusEnum new_status, bool persist) = 0;

    /// \brief Switches the operative status of a connector within this EVSE
    /// \param connector_id The ID of the connector
    /// \param new_status The operative status to switch to
    /// \param persist True the updated operative state should be persisted
    virtual void set_connector_operative_status(std::int32_t connector_id, OperationalStatusEnum new_status,
                                                bool persist) = 0;

    /// \brief Restores the operative status of a connector within this EVSE to the persisted status and recomputes its
    /// effective status \param connector_id The ID of the connector
    virtual void restore_connector_operative_status(std::int32_t connector_id) = 0;

    /// \brief Get the operational status of a connector within this evse.
    /// \param connector_id The id of the connector.
    /// \return The operational status.
    virtual OperationalStatusEnum get_connector_effective_operational_status(const std::int32_t connector_id) = 0;

    /// \brief Returns the phase type for the EVSE based on its SupplyPhases. It can be AC, DC, or Unknown.
    virtual CurrentPhaseType get_current_phase_type() = 0;

    ///
    /// \brief Set metervalue triggers for California Pricing.
    /// \param trigger_metervalue_on_power_kw   Send metervalues on this amount of kw (with hysteresis).
    /// \param trigger_metervalue_on_energy_kwh Send metervalues when this kwh is reached.
    /// \param trigger_metervalue_at_time       Send metervalues at a specific time.
    /// \param send_metervalue_function         Function used to send the metervalues.
    /// \param io_context                       io context for the timers.
    ///
    virtual void set_meter_value_pricing_triggers(
        std::optional<double> trigger_metervalue_on_power_kw, std::optional<double> trigger_metervalue_on_energy_kwh,
        std::optional<DateTime> trigger_metervalue_at_time,
        std::function<void(const std::vector<MeterValue>& meter_values)> send_metervalue_function,
        boost::asio::io_context& io_context) = 0;
};

/// \brief Represents an EVSE. An EVSE can contain multiple Connector objects, but can only supply energy to one of
/// them.
class Evse : public EvseInterface {

private:
    std::int32_t evse_id;
    DeviceModelAbstract& device_model;
    std::map<std::int32_t, std::unique_ptr<Connector>> id_connector_map;
    std::function<void(const MeterValue& meter_value, EnhancedTransaction& transaction)> transaction_meter_value_req;
    std::function<void(std::int32_t evse_id)> pause_charging_callback;
    std::unique_ptr<EnhancedTransaction> transaction; // pointer to active transaction (can be nullptr)
    MeterValue meter_value;                           // represents current meter value
    std::recursive_mutex meter_value_mutex;
    Everest::SteadyTimer sampled_meter_values_timer;
    std::shared_ptr<DatabaseHandler> database_handler;

    std::optional<double> trigger_metervalue_on_power_kw;
    std::optional<double> trigger_metervalue_on_energy_kwh;
    std::unique_ptr<Everest::SystemTimer> trigger_metervalue_at_time_timer;
    std::optional<double> last_triggered_metervalue_power_kw;
    std::function<void(const std::vector<MeterValue>& meter_values)> send_metervalue_function;
    boost::asio::io_context io_context;

    /// \brief gets the active import energy meter value from meter_value, normalized to Wh.
    std::optional<float> get_active_import_register_meter_value();

    /// \brief function to check if the max energy has been exceeded, calls pause_charging_callback if so.
    void check_max_energy_on_invalid_id();

    /// \brief Start all metering timers referenced to \p timestamp
    /// \param timestamp
    void start_metering_timers(const DateTime& timestamp);

    ///
    /// \brief Send metervalue to CSMS after a pricing trigger occured.
    /// \param meter_value  The metervalue to send.
    ///
    void send_meter_value_on_pricing_trigger(const MeterValue& meter_value);

    ///
    /// \brief Reset pricing triggers.
    ///
    /// Resets timer, set all pricing trigger related members to std::nullopt and / or nullptr.
    ///
    void reset_pricing_triggers();

    AverageMeterValues aligned_data_updated;
    AverageMeterValues aligned_data_tx_end;

    /// \brief Restores the open transaction of this EVSE from the database, if there is one. It is neither resumed nor
    /// ended yet.
    void restore_transaction();

    /// \brief Writes the current transaction to the database. If that fails the transaction continues, but is not
    /// restored after a restart.
    void store_transaction();

    /// \brief Delete the transaction related to this EVSE from the database, if there is one.
    void delete_database_transaction();

    /// \brief Component responsible for maintaining and persisting the operational status of CS, EVSEs, and connectors.
    std::shared_ptr<ComponentStateManagerInterface> component_state_manager;

    ///
    /// \brief Get connector type of Connector
    /// \param connector_id     Connector id
    /// \return The connector type. If evse or connector id is not correct: std::nullopt.
    ///
    std::optional<CiString<20>> get_evse_connector_type(const std::uint32_t connector_id) const;

public:
    /// \brief Construct a new Evse object
    /// \param evse_id id of the evse
    /// \param number_of_connectors of the evse
    /// \param device_model reference to the device model
    /// \param database_handler shared_ptr to the database handler
    /// \param component_state_manager shared_ptr to the component state manager
    /// \param transaction_meter_value_req that is called to transmit a meter value request related to a transaction
    /// \param pause_charging_callback that is called when the charging should be paused due to max energy on
    /// invalid id being exceeded
    Evse(const std::int32_t evse_id, const std::int32_t number_of_connectors, DeviceModelAbstract& device_model,
         std::shared_ptr<DatabaseHandler> database_handler,
         std::shared_ptr<ComponentStateManagerInterface> component_state_manager,
         const std::function<void(const MeterValue& meter_value, EnhancedTransaction& transaction)>&
             transaction_meter_value_req,
         const std::function<void(std::int32_t evse_id)>& pause_charging_callback);

    ~Evse() override;

    std::int32_t get_id() const override;

    std::uint32_t get_number_of_connectors() const override;
    bool does_connector_exist(const CiString<20> connector_type) const override;
    std::optional<ConnectorStatusEnum> get_connector_status(std::optional<CiString<20>> connector_type) override;

    void open_transaction(const std::string& transaction_id, const std::int32_t connector_id, const DateTime& timestamp,
                          const MeterValue& meter_start, const std::optional<IdToken>& id_token,
                          const std::optional<IdToken>& group_id_token,
                          const std::optional<std::int32_t> reservation_id,
                          const ChargingStateEnum charging_state) override;
    void close_transaction(const DateTime& timestamp, const MeterValue& meter_stop, const ReasonEnum& reason) override;
    bool resume_transaction(const ChargingStateEnum charging_state) override;

    /// \brief Start checking if the max energy on invalid id has exceeded.
    ///        Will call pause_charging_callback when that happens.
    void start_checking_max_energy_on_invalid_id() override;

    bool has_active_transaction() const override;
    bool has_active_transaction(const std::int32_t connector_id) const override;
    void release_transaction() override;
    std::unique_ptr<EnhancedTransaction>& get_transaction() override;

    void submit_event(const std::int32_t connector_id, ConnectorEvent event) override;

    void on_meter_value(const MeterValue& meter_value) override;
    MeterValue get_meter_value() override;

    MeterValue get_idle_meter_value() override;
    void clear_idle_meter_values() override;

    Connector* get_connector(std::int32_t connector_id) const override;

    OperationalStatusEnum get_effective_operational_status() override;
    void set_evse_operative_status(OperationalStatusEnum new_status, bool persist) override;
    void set_connector_operative_status(std::int32_t connector_id, OperationalStatusEnum new_status,
                                        bool persist) override;
    void restore_connector_operative_status(std::int32_t connector_id) override;
    OperationalStatusEnum get_connector_effective_operational_status(const std::int32_t connector_id) override;

    CurrentPhaseType get_current_phase_type() override;

    ///
    /// \brief Set pricing triggers to send the meter value.
    /// \param trigger_metervalue_on_power_kw   Trigger for this amount of kw
    /// \param trigger_metervalue_on_energy_kwh Trigger when amount of kwh is reached
    /// \param trigger_metervalue_at_time       Trigger for a specific time
    /// \param send_metervalue_function         Function to send metervalues when trigger 'fires'
    /// \param io_context                       Io service needed for the timer
    ///
    void set_meter_value_pricing_triggers(
        std::optional<double> trigger_metervalue_on_power_kw, std::optional<double> trigger_metervalue_on_energy_kwh,
        std::optional<DateTime> trigger_metervalue_at_time,
        std::function<void(const std::vector<MeterValue>& meter_values)> send_metervalue_function,
        boost::asio::io_context& io_context) override;
};

} // namespace v2
} // namespace ocpp
