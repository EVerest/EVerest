#pragma once

#include <cstdint>
#include <memory>

#include <ocpp/common/connectivity_manager.hpp>
#include <ocpp/v2/device_model.hpp>
#include <ocpp/v2/functional_blocks/remote_transaction_control.hpp>

#include <ocpp/v2/messages/BootNotification.hpp>
#include <ocpp/v2/messages/ClearDisplayMessage.hpp>
#include <ocpp/v2/messages/DataTransfer.hpp>
#include <ocpp/v2/messages/GetDisplayMessages.hpp>
#include <ocpp/v2/messages/GetLog.hpp>
#include <ocpp/v2/messages/RequestStartTransaction.hpp>
#include <ocpp/v2/messages/ReserveNow.hpp>
#include <ocpp/v2/messages/SetDisplayMessage.hpp>
#include <ocpp/v2/messages/TransactionEvent.hpp>
#include <ocpp/v2/messages/UnlockConnector.hpp>
#include <ocpp/v2/messages/UpdateFirmware.hpp>

#include <ocpp/v21/functional_blocks/der_control.hpp>
#include <ocpp/v21/messages/SetDERControl.hpp>

namespace ocpp::v2 {
struct Callbacks {
    /// @addtogroup ocpp201_callbacks OCPP 2.0.1 callbacks
    /// Callbacks will call be called when necessary and must be implemented by the calling class.
    /// @{

    /// @name Callbacks
    /// Callbacks
    /// @{

    /// \brief Function to check if the callback struct is completely filled. All std::functions should hold a function,
    ///       all std::optional<std::functions> should either be empty or hold a function.
    /// \param device_model The device model, to check if certain modules are enabled / available.
    /// \param evse_connector_structure The evse_connector_structure is used to check variables for specific evse and/or
    /// connector
    ///
    /// \retval false if any of the normal callbacks are nullptr or any of the optional ones are filled with a nullptr
    ///        true otherwise
    bool all_callbacks_valid(std::shared_ptr<DeviceModelAbstract> device_model,
                             const std::map<std::int32_t, std::int32_t>& evse_connector_structure) const;

    ///
    /// \brief Callback if reset is allowed. If evse_id has a value, reset only applies to the given evse id. If it has
    ///        no value, applies to complete charging station.
    ///
    std::function<bool(const std::optional<const std::int32_t> evse_id, const ResetEnum& reset_type)>
        is_reset_allowed_callback;
    ///
    /// \brief Callback to perform an accepted reset. With reset_type ImmediateAndResume the ongoing transactions were
    ///        not stopped and are to be resumed after the reset (OCPP 2.1 B13, or an Immediate reset with
    ///        InternalCtrlr.ResumeTransactionsOnReset). This type is also passed to is_reset_allowed_callback.
    ///
    std::function<void(const std::optional<const std::int32_t> evse_id, const ResetEnum& reset_type)> reset_callback;
    std::function<RequestStartStopStatusEnum(const std::int32_t evse_id, const ReasonEnum& stop_reason)>
        stop_transaction_callback;
    std::function<void(const std::int32_t evse_id)> pause_charging_callback;

    /// \brief Used to notify the user of libocpp that the Operative/Inoperative state of the charging station changed
    /// If as a result the state of EVSEs or connectors changed as well, libocpp will additionally call the
    /// evse_effective_operative_status_changed_callback once for each EVSE whose status changed, and
    /// connector_effective_operative_status_changed_callback once for each connector whose status changed.
    /// If left empty, the callback is ignored.
    /// \param new_status The operational status the CS switched to
    std::optional<std::function<void(const OperationalStatusEnum new_status)>>
        cs_effective_operative_status_changed_callback;

    /// \brief Used to notify the user of libocpp that the Operative/Inoperative state of an EVSE changed
    /// If as a result the state of connectors changed as well, libocpp will additionally call the
    /// connector_effective_operative_status_changed_callback once for each connector whose status changed.
    /// If left empty, the callback is ignored.
    /// \param evse_id The id of the EVSE
    /// \param new_status The operational status the EVSE switched to
    std::optional<std::function<void(const std::int32_t evse_id, const OperationalStatusEnum new_status)>>
        evse_effective_operative_status_changed_callback;

    /// \brief Used to notify the user of libocpp that the Operative/Inoperative state of a connector changed.
    /// \param evse_id The id of the EVSE
    /// \param connector_id The ID of the connector within the EVSE
    /// \param new_status The operational status the connector switched to
    std::function<void(const std::int32_t evse_id, const std::int32_t connector_id,
                       const OperationalStatusEnum new_status)>
        connector_effective_operative_status_changed_callback;

    std::function<GetLogResponse(const GetLogRequest& request)> get_log_request_callback;
    std::function<UnlockConnectorResponse(const std::int32_t evse_id, const std::int32_t connecor_id)>
        unlock_connector_callback;
    /// \brief Decides whether a RequestStartTransactionRequest is accepted. It is called after the checks of the
    /// charging station have passed, the validation of the charging profile included, and before the response is
    /// sent, so it blocks the handling of further messages until it returns. On Rejected neither the remote start id
    /// nor the charging profile is stored. After Accepted the request is still rejected if the charging profile
    /// cannot be stored. If left empty, such requests are accepted.
    std::optional<std::function<RemoteStartValidationResult(const RequestStartTransactionRequest& request)>>
        validate_remote_start_callback;
    /// \brief Called for every RequestStartTransactionRequest with the response to it, after the response was handed
    /// over for sending. If the status of \p response is Accepted, the authorization of the id token of \p request is
    /// to be started; \p authorize_remote_start tells whether an AuthorizeRequest has to precede the transaction. If
    /// it is Rejected, the call is for information only. It runs on the thread that handles the messages of the CSMS
    /// and must not block.
    std::function<void(const RequestStartTransactionRequest& request, const bool authorize_remote_start,
                       const RequestStartTransactionResponse& response)>
        remote_start_transaction_callback;

    ///
    /// \brief Check if the current reservation for the given evse id is made for the id token / group id token.
    /// \return The reservation check status of this evse / id token.
    ///
    std::function<ocpp::ReservationCheckStatus(const std::int32_t evse_id, const CiString<255> idToken,
                                               const std::optional<CiString<255>> groupIdToken)>
        is_reservation_for_token_callback;
    std::function<UpdateFirmwareResponse(const UpdateFirmwareRequest& request)> update_firmware_request_callback;
    // callback to be called when a variable has been changed by the CSMS
    std::optional<std::function<void(const SetVariableData& set_variable_data)>> variable_changed_callback;
    // callback is called when receiving a SetNetworkProfile.req from the CSMS
    std::optional<std::function<SetNetworkProfileStatusEnum(
        const std::int32_t configuration_slot, const NetworkConnectionProfile& network_connection_profile)>>
        validate_network_profile_callback;
    std::optional<ConfigureNetworkConnectionProfileCallback> configure_network_connection_profile_callback;
    std::optional<std::function<void(const ocpp::DateTime& currentTime)>> time_sync_callback;

    /// \brief Callback function is called when a OCPP message is sent or received
    std::optional<std::function<void(const std::string& message, MessageDirection direction)>> ocpp_messages_callback;

    ///
    /// \brief callback function that can be used to react to a security event callback. This callback is
    /// called only if the SecurityEvent occured internally within libocpp
    /// Typically this callback is used to log security events in the security log
    ///
    std::function<void(const CiString<50>& event_type, const std::optional<CiString<255>>& tech_info)>
        security_event_callback;

    /// \brief Callback for indicating when a charging profile is received and was accepted.
    std::function<void()> set_charging_profiles_callback;

    /// \brief  Callback for when a bootnotification response is received
    std::optional<std::function<void(const ocpp::v2::BootNotificationResponse& boot_notification_response)>>
        boot_notification_callback;

    /// \brief Callback function that can be used to get (human readable) customer information based on the given
    /// arguments
    std::optional<std::function<std::string(const std::optional<CertificateHashDataType> customer_certificate,
                                            const std::optional<IdToken> id_token,
                                            const std::optional<CiString<64>> customer_identifier)>>
        get_customer_information_callback;

    /// \brief Callback function that can be called to clear customer information based on the given arguments
    std::optional<std::function<void(const std::optional<CertificateHashDataType> customer_certificate,
                                     const std::optional<IdToken> id_token,
                                     const std::optional<CiString<64>> customer_identifier)>>
        clear_customer_information_callback;

    /// \brief Callback function that can be called when all connectors are unavailable
    std::optional<std::function<void()>> all_connectors_unavailable_callback;

    /// \brief Callback function that can be used to handle arbitrary data transfers for all vendorId and
    /// messageId
    std::optional<std::function<DataTransferResponse(const DataTransferRequest& request)>> data_transfer_callback;

    /// \brief Callback function that is called when a transaction_event was sent to the CSMS
    std::optional<std::function<void(const TransactionEventRequest& transaction_event)>> transaction_event_callback;

    /// \brief Callback function that is called when a transaction_event_response was received from the CSMS
    std::optional<std::function<void(const TransactionEventRequest& transaction_event,
                                     const TransactionEventResponse& transaction_event_response)>>
        transaction_event_response_callback;

    /// \brief Callback function is called when the websocket connection status changes
    std::optional<std::function<void(const bool is_connected, const int configuration_slot,
                                     const NetworkConnectionProfile& network_connection_profile,
                                     const OcppProtocolVersion ocpp_version)>>
        connection_state_changed_callback;

    /// \brief Callback functions called for get / set / clear display messages
    std::optional<std::function<std::vector<DisplayMessage>(const GetDisplayMessagesRequest& request)>>
        get_display_message_callback;
    std::optional<std::function<SetDisplayMessageResponse(const std::vector<DisplayMessage>& display_messages)>>
        set_display_message_callback;
    std::optional<std::function<ClearDisplayMessageResponse(const ClearDisplayMessageRequest& request)>>
        clear_display_message_callback;

    /// \brief Callback function is called when running cost is set.
    std::optional<std::function<void(const RunningCost& running_cost, const std::uint32_t number_of_decimals,
                                     std::optional<std::string> currency_code)>>
        set_running_cost_callback;

    /// \brief Callback function is called when a TransactionEventResponse message from the CSMS is received that
    /// contains tariff and cost information.
    std::optional<std::function<void(const TariffMessage& message)>> tariff_message_callback;

    /// \brief Callback function is called on startup and whenever the applicable default price changes (e.g. after a
    /// connectivity state change or a configuration update that affects the fallback price variables). The argument
    /// contains the price text in one or more languages; the first entry uses the configured default language.
    std::optional<std::function<void(const std::vector<DisplayMessageContent>& messages)>> default_price_callback;

    /// \brief Callback function is called when a reservation request is received from the CSMS
    std::optional<std::function<ReserveNowStatusEnum(const ReserveNowRequest& request)>> reserve_now_callback;
    /// \brief Callback function is called when a cancel reservation request is received from the CSMS
    std::optional<std::function<bool(const std::int32_t reservationId)>> cancel_reservation_callback;

    /// @} // End ocpp 201 callbacks group / topic

    /// \brief Callback function is called when an update to the allowed energy transfer modes has been received,
    /// OCPP 2.1
    std::optional<std::function<bool(const std::vector<ocpp::v2::EnergyTransferModeEnum> allowed_energy_transfer_modes,
                                     const CiString<36> transaction_id)>>
        update_allowed_energy_transfer_modes_callback;

    /// \brief Carries the full set of currently-active DER controls, emitted after every accepted transition.
    /// The provider replaces its applied set wholesale from this argument rather than tracking transitions.
    std::optional<std::function<void(const std::vector<ocpp::v21::SetDERControlRequest>& active_controls)>>
        der_active_directives_callback;

    /// @} // End group
};
} // namespace ocpp::v2
