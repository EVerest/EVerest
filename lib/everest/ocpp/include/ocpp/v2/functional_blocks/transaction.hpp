// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <everest/util/async/monitor.hpp>

#include <ocpp/v2/message_handler.hpp>

namespace ocpp::v2 {
struct FunctionalBlockContext;
class AuthorizationInterface;
class AvailabilityInterface;
class SmartChargingInterface;
class TariffAndCostInterface;

struct GetTransactionStatusRequest;

using TransactionEventCallback = std::function<void(const TransactionEventRequest& transaction_event)>;
using ResetCallback = std::function<void(const std::optional<const std::int32_t> evse_id, const ResetEnum& reset_type)>;
using TransactionEventResponseCallback = std::function<void(
    const TransactionEventRequest& transaction_event, const TransactionEventResponse& transaction_event_response)>;
using StopTransactionCallback =
    std::function<RequestStartStopStatusEnum(const std::int32_t evse_id, const ReasonEnum& stop_reason)>;
using PauseChargingCallback = std::function<void(const std::int32_t evse_id)>;

class TransactionInterface : public MessageHandlerInterface {
public:
    ~TransactionInterface() override = default;

    /// \brief Event handler that should be called when a transaction has started
    /// \param evse_id
    /// \param connector_id
    /// \param session_id
    /// \param timestamp
    /// \param trigger_reason
    /// \param meter_start
    /// \param id_token
    /// \param group_id_token   Optional group id token
    /// \param reservation_id
    /// \param remote_start_id
    /// \param charging_state   The new charging state
    virtual void on_transaction_started(const std::int32_t evse_id, const std::int32_t connector_id,
                                        const std::string& session_id, const DateTime& timestamp,
                                        const TriggerReasonEnum trigger_reason, const MeterValue& meter_start,
                                        const std::optional<IdToken>& id_token,
                                        const std::optional<IdToken>& group_id_token,
                                        const std::optional<std::int32_t>& reservation_id,
                                        const std::optional<std::int32_t>& remote_start_id,
                                        const ChargingStateEnum charging_state) = 0;

    /// \brief Event handler that should be called when a transaction has finished
    /// \param evse_id
    /// \param timestamp
    /// \param meter_stop
    /// \param reason
    /// \param id_token
    /// \param signed_meter_value
    /// \param charging_state
    virtual void on_transaction_finished(
        const std::int32_t evse_id, const DateTime& timestamp, const MeterValue& meter_stop, const ReasonEnum reason,
        const TriggerReasonEnum trigger_reason, const std::optional<IdToken>& id_token,
        const std::optional<std::string>& signed_meter_value, const ChargingStateEnum charging_state,
        const std::optional<SignedMeterValue>& start_signed_meter_value = std::nullopt) = 0;

    /// \brief Event handler that should be called when a transaction that was restored after a restart is resumed
    /// (OCPP 2.1 E17, B13). Sends TransactionEvent(Updated) with the given trigger reason (B13.FR.30, E17.FR.14) and
    /// the latest meter value of the evse, with the context Interruption.End and the measurands of
    /// SampledDataTxUpdatedMeasurands. Persists the charging state and starts the metering of the transaction.
    /// \param evse_id          The evse of the restored transaction
    /// \param charging_state   The charging state the transaction is resumed in
    /// \param trigger_reason   TxResumed for OCPP 2.1
    /// \param signed_interruption_values Optional sampled values with signed meter records of the interruption, added
    /// after the latest meter value. Left out unless SampledDataCtrlr.SignReadings is true.
    /// \return true if the transaction was resumed, false if the evse has no restored transaction
    virtual bool on_transaction_resumed(const std::int32_t evse_id, const ChargingStateEnum charging_state,
                                        const TriggerReasonEnum trigger_reason,
                                        const std::optional<MeterValue>& signed_interruption_values) = 0;

    /* OCPP message requests */

    // Functional Block E: Transactions
    virtual void transaction_event_req(const TransactionEventEnum& event_type, const DateTime& timestamp,
                                       const Transaction& transaction, const TriggerReasonEnum& trigger_reason,
                                       const std::int32_t seq_no, const std::optional<std::int32_t>& cable_max_current,
                                       const std::optional<EVSE>& evse, const std::optional<IdToken>& id_token,
                                       const std::optional<std::vector<MeterValue>>& meter_value,
                                       const std::optional<std::int32_t>& number_of_phases_used, const bool offline,
                                       const std::optional<std::int32_t>& reservation_id,
                                       const bool initiated_by_trigger_message = false) = 0;

    virtual void set_remote_start_id_for_evse(const std::int32_t evse_id, const IdToken id_token,
                                              const std::int32_t remote_start_id) = 0;
    virtual void schedule_reset(const std::optional<std::int32_t> reset_scheduled_evseid) = 0;
};

class TransactionBlock : public TransactionInterface {
public:
    TransactionBlock(const FunctionalBlockContext& functional_block_context,
                     MessageQueue<v2::MessageType>& message_queue, AuthorizationInterface& authorization,
                     AvailabilityInterface& availability, SmartChargingInterface* smart_charging,
                     TariffAndCostInterface& tariff_and_cost, StopTransactionCallback stop_transaction_callback,
                     PauseChargingCallback pause_charging_callback,
                     std::optional<TransactionEventCallback> transaction_event_callback,
                     std::optional<TransactionEventResponseCallback> transaction_event_response_callback,
                     ResetCallback reset_callback);
    void handle_message(const ocpp::EnhancedMessage<MessageType>& message) override;
    void on_transaction_started(const std::int32_t evse_id, const std::int32_t connector_id,
                                const std::string& session_id, const DateTime& timestamp,
                                const TriggerReasonEnum trigger_reason, const MeterValue& meter_start,
                                const std::optional<IdToken>& id_token, const std::optional<IdToken>& group_id_token,
                                const std::optional<std::int32_t>& reservation_id,
                                const std::optional<std::int32_t>& remote_start_id,
                                const ChargingStateEnum charging_state) override;
    void on_transaction_finished(const std::int32_t evse_id, const DateTime& timestamp, const MeterValue& meter_stop,
                                 const ReasonEnum reason, const TriggerReasonEnum trigger_reason,
                                 const std::optional<IdToken>& id_token,
                                 const std::optional<std::string>& signed_meter_value,
                                 const ChargingStateEnum charging_state,
                                 const std::optional<SignedMeterValue>& start_signed_meter_value) override;
    bool on_transaction_resumed(const std::int32_t evse_id, const ChargingStateEnum charging_state,
                                const TriggerReasonEnum trigger_reason,
                                const std::optional<MeterValue>& signed_interruption_values) override;
    void transaction_event_req(const TransactionEventEnum& event_type, const DateTime& timestamp,
                               const Transaction& transaction, const TriggerReasonEnum& trigger_reason,
                               const std::int32_t seq_no, const std::optional<std::int32_t>& cable_max_current,
                               const std::optional<EVSE>& evse, const std::optional<IdToken>& id_token,
                               const std::optional<std::vector<MeterValue>>& meter_value,
                               const std::optional<std::int32_t>& number_of_phases_used, const bool offline,
                               const std::optional<std::int32_t>& reservation_id,
                               const bool initiated_by_trigger_message = false) override;
    void set_remote_start_id_for_evse(const std::int32_t evse_id, const IdToken id_token,
                                      const std::int32_t remote_start_id) override;
    void schedule_reset(const std::optional<std::int32_t> reset_scheduled_evseid) override;

private:
    // Members
    const FunctionalBlockContext& context;
    MessageQueue<v2::MessageType>& message_queue;
    AuthorizationInterface& authorization;
    AvailabilityInterface& availability;
    SmartChargingInterface* smart_charging;
    TariffAndCostInterface& tariff_and_cost;
    StopTransactionCallback stop_transaction_callback;
    PauseChargingCallback pause_charging_callback;
    std::optional<TransactionEventCallback> transaction_event_callback;
    std::optional<TransactionEventResponseCallback> transaction_event_response_callback;
    ResetCallback reset_callback;

    /// \brief Written by the message-handler thread (handle_remote_start_transaction_request), read and
    /// erased by the EVerest module thread (on_authorized / on_charging_state_changed via transaction_event_req).
    everest::lib::util::monitor<std::map<std::int32_t, std::pair<IdToken, std::int32_t>>> remote_start_id_per_evse;
    /// \brief Used when an 'OnIdle' reset is requested, to perform the reset after the charging has stopped.
    bool reset_scheduled;
    /// \brief If `reset_scheduled` is true and the reset is for a specific evse id, it will be stored in this member.
    std::set<std::int32_t> reset_scheduled_evseids;

    // Functions
    /* OCPP message handlers */

    // Functional Block E: Transaction
    void handle_transaction_event_response(const EnhancedMessage<v2::MessageType>& message);
    void handle_get_transaction_status(const Call<GetTransactionStatusRequest> call);
};
} // namespace ocpp::v2
