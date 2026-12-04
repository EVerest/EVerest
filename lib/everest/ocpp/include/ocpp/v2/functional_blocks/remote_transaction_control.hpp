// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <optional>

#include <ocpp/v2/message_handler.hpp>
#include <ocpp/v2/ocpp_types.hpp>

namespace ocpp::v2 {
struct FunctionalBlockContext;
class EvseInterface;

class TransactionInterface;
class SmartChargingInterface;
class MeterValuesInterface;
class AvailabilityInterface;
class FirmwareUpdateInterface;
class SecurityInterface;
class ReservationInterface;
class ProvisioningInterface;

struct UnlockConnectorRequest;
struct RequestStartTransactionRequest;
struct RequestStartTransactionResponse;
struct RequestStopTransactionRequest;
struct TriggerMessageRequest;
struct UnlockConnectorResponse;

/// \brief Verdict of the validate_remote_start_callback
struct RemoteStartValidationResult {
    RequestStartStopStatusEnum status;
    std::optional<StatusInfo> status_info; ///< sent as statusInfo of the response on Rejected
};

using UnlockConnectorCallback =
    std::function<UnlockConnectorResponse(const std::int32_t evse_id, const std::int32_t connecor_id)>;
using RemoteStartTransactionCallback = std::function<RequestStartStopStatusEnum(
    const RequestStartTransactionRequest& request, const bool authorize_remote_start)>;
using ValidateRemoteStartCallback =
    std::function<RemoteStartValidationResult(const RequestStartTransactionRequest& request)>;
using RemoteStartResponseCallback =
    std::function<void(const RequestStartTransactionRequest& request, const RequestStartTransactionResponse& response)>;
using StopTransactionCallback =
    std::function<RequestStartStopStatusEnum(const std::int32_t evse_id, const ReasonEnum& stop_reason)>;

class RemoteTransactionControlInterface : public MessageHandlerInterface {
public:
    ~RemoteTransactionControlInterface() override = default;
};

class RemoteTransactionControl : public RemoteTransactionControlInterface {
public:
    RemoteTransactionControl(const FunctionalBlockContext& functional_block_context, TransactionInterface& transaction,
                             SmartChargingInterface* smart_charging, MeterValuesInterface& meter_values,
                             AvailabilityInterface& availability, FirmwareUpdateInterface& firmware_update,
                             SecurityInterface& security, ReservationInterface* reservation,
                             ProvisioningInterface& provisioning, UnlockConnectorCallback unlock_connector_callback,
                             RemoteStartTransactionCallback remote_start_transaction_callback,
                             std::optional<ValidateRemoteStartCallback> validate_remote_start_callback,
                             std::optional<RemoteStartResponseCallback> remote_start_response_callback,
                             StopTransactionCallback stop_transaction_callback,
                             std::atomic<RegistrationStatusEnum>& registration_status,
                             std::atomic<UploadLogStatusEnum>& upload_log_status,
                             std::atomic<std::int32_t>& upload_log_status_id);
    void handle_message(const ocpp::EnhancedMessage<MessageType>& message) override;

private:
    // Members
    const FunctionalBlockContext& context;

    TransactionInterface& transaction;
    SmartChargingInterface* smart_charging;
    MeterValuesInterface& meter_values;
    AvailabilityInterface& availability;
    FirmwareUpdateInterface& firmware_update;
    SecurityInterface& security;
    ReservationInterface* reservation;
    ProvisioningInterface& provisioning;

    UnlockConnectorCallback unlock_connector_callback;
    RemoteStartTransactionCallback remote_start_transaction_callback;
    std::optional<ValidateRemoteStartCallback> validate_remote_start_callback;
    std::optional<RemoteStartResponseCallback> remote_start_response_callback;
    StopTransactionCallback stop_transaction_callback;

    std::atomic<RegistrationStatusEnum>& registration_status;
    std::atomic<UploadLogStatusEnum>& upload_log_status;
    std::atomic<std::int32_t>& upload_log_status_id;

    // Functions
    /* OCPP message handlers */

    // Function Block F: Remote transaction control
    void handle_unlock_connector(Call<UnlockConnectorRequest> call);
    void handle_remote_start_transaction_request(Call<RequestStartTransactionRequest> call);
    void handle_remote_stop_transaction_request(Call<RequestStopTransactionRequest> call);
    void handle_trigger_message(Call<TriggerMessageRequest> call);

    // Helper functions
    ///
    /// \brief Check if EVSE connector is reserved for another than the given id token and / or group id token.
    /// \param evse             The evse id that must be checked. Reservation will be checked for all connectors.
    /// \param id_token         The id token to check if it is reserved for that token.
    /// \param group_id_token   The group id token to check if it is reserved for that group id.
    /// \return The status of the reservation for this evse, id token and group id token.
    ///
    ReservationCheckStatus is_evse_reserved_for_other(const EvseInterface& evse, const IdToken& id_token,
                                                      const std::optional<IdToken>& group_id_token) const;

    ///
    /// \brief Ask the validate_remote_start_callback, if there is one, for its verdict on the \p request.
    /// \param request   The request the charging station itself would accept.
    /// \param response  Receives the statusInfo of the verdict when the request is rejected.
    /// \return False if the callback rejects the request.
    ///
    bool is_remote_start_validated(const RequestStartTransactionRequest& request,
                                   RequestStartTransactionResponse& response) const;
};
} // namespace ocpp::v2
