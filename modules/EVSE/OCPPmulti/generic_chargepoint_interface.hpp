// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <everest/ocpp_module_common/custom_error_mapping.hpp>
#include <everest/ocpp_module_common/device_model/config_service_binding.hpp>
#include <everest/ocpp_module_common/device_model/everest_device_model.hpp>
#include <everest/ocpp_module_common/device_model/external_owners.hpp>
#include <everest/ocpp_module_common/error_handling.hpp>
#include <everest/ocpp_module_common/transaction_handler.hpp>

#include <generated/types/authorization.hpp>
#include <generated/types/charger_information.hpp>
#include <generated/types/energy.hpp>
#include <generated/types/evse_board_support.hpp>
#include <generated/types/evse_manager.hpp>
#include <generated/types/iso15118.hpp>
#include <generated/types/ocpp.hpp>
#include <generated/types/powermeter.hpp>
#include <generated/types/reservation.hpp>
#include <generated/types/session_cost.hpp>
#include <generated/types/system.hpp>
#include <ocpp/v16/charge_point.hpp>
#include <ocpp/v16/messages/GetConfiguration.hpp>
#include <ocpp/v2/charge_point.hpp>

#include "resume_policy.hpp"
#include <ocpp/v2/charge_point_callbacks.hpp>
#include <ocpp/v2/device_model_storage_interface.hpp>
#include <ocpp/v2/messages/Authorize.hpp>
#include <ocpp/v2/messages/ChangeAvailability.hpp>
#include <ocpp/v2/messages/Get15118EVCertificate.hpp>
#include <ocpp/v2/messages/NotifyEVChargingNeeds.hpp>
#include <ocpp/v2/ocpp_enums.hpp>
#include <ocpp/v2/ocpp_types.hpp>
#include <ocpp/v2/types.hpp>
#include <ocpp/v21/messages/NotifyDERAlarm.hpp>
#include <ocpp/v21/messages/SetDERControl.hpp>

#include <chrono>
#include <cstdint>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>

namespace ocpp_multi {

constexpr const auto SQL_CORE_MIGRATIONS = "core_migrations";

/// \brief SetVariableResult plus the value for a synthesized monitor event (v16 direct
///        device-model writes only).
struct SetVariableOutcome {
    ocpp::v2::SetVariableResult result;
    /// Unset: no event. Empty: committed write-only value (masked like the v2 MonitoringUpdater).
    std::optional<std::string> monitor_value;
};

struct GenericChargePointCallbacks {
    virtual ~GenericChargePointCallbacks() = default;

    enum class ResetType : std::uint8_t {
        // v1.6
        Hard,
        Soft,
        // v2
        Immediate,
        OnIdle,
        ImmediateAndResume,
    };

    // A reset that keeps the ongoing transactions and resumes them after the restart
    struct TransactionResumption {
        bool allow_energy_transfer{true};
        // How long the reset waits at most, unless ResetStopDelay is longer, for the energy transfer to pause and, with
        // OCPP 2.x, for the CSMS to acknowledge the transaction messages (OCPP 2.x: OCPPCommCtrlr.MessageTimeout,
        // OCPP 1.6: WaitForStopTransactionsOnResetTimeout)
        std::chrono::seconds report_timeout{0};
    };

    struct IdToken {
        ocpp::v2::IdToken token;
        bool prevalidated;
        std::vector<std::int32_t> connectors;   // v1.6 only
        std::optional<std::int32_t> evse_id;    // v2.x only
        std::optional<std::int32_t> request_id; // v2.x only
        std::optional<ocpp::v2::IdToken> group_id_token;
    };

    struct RemoteStartRequest {
        ocpp::v2::IdToken token;
        std::optional<ocpp::v2::IdToken> group_id_token; // v2.x only
        std::optional<std::int32_t> evse_id;             // the EVSE the request names, if any
        std::optional<std::int32_t> remote_start_id;     // v2.x only
    };

    struct RemoteStartVerdict {
        bool accepted{false};
        std::optional<ocpp::v2::StatusInfo> status_info;
    };

    virtual void cb_all_connectors_unavailable() = 0;
    virtual void cb_boot_notification(const ocpp::v2::BootNotificationResponse& boot_notification_response) = 0;
    virtual bool cb_cancel_reservation(std::int32_t reservation_id) = 0;
    virtual void cb_charging_needs(std::int32_t extensions_id,
                                   const types::iso15118::ChargingNeeds& charging_needs) = 0;
    virtual ocpp::v2::ClearDisplayMessageResponse
    cb_clear_display_message(const ocpp::v2::ClearDisplayMessageRequest& request) = 0;
    virtual std::future<ocpp::ConfigNetworkResult>
    cb_configure_network_connection_profile(std::int32_t configuration_slot,
                                            const ocpp::v2::NetworkConnectionProfile& network_connection_profile) = 0;
    /// \brief Applies the requested availability and reports the connector's effective state to the CSMS.
    /// \return true when the effective state matches the requested one.
    virtual bool cb_connector_effective_operative_status(std::int32_t evse_id, std::int32_t connector_id,
                                                         ocpp::v2::OperationalStatusEnum new_status) = 0;
    virtual void cb_connection_state_changed(const types::ocpp::ConnectionStatus& connection_status,
                                             ocpp::OcppProtocolVersion protocol_version) = 0;
    virtual ocpp::v2::DataTransferResponse cb_data_transfer(const ocpp::v2::DataTransferRequest& request) = 0;
    virtual void cb_default_price(const types::session_cost::DefaultPrice& messages) = 0;
    /// \brief Carries the full set of currently-active DER controls, emitted after every accepted transition.
    virtual void cb_der_active_directives(const std::vector<ocpp::v21::SetDERControlRequest>& active_controls) = 0;
    virtual void cb_enforced_limits(std::int32_t evse_id, const types::energy::EnforcedLimits& limits) = 0;
    virtual void cb_ev_info(std::int32_t evse_id, const types::evse_manager::EVInfo& ev_info) = 0;
    virtual void cb_fault_cleared_handler(std::int32_t evse_id, const Everest::error::Error& error) = 0;
    virtual void cb_fault_handler(std::int32_t evse_id, const Everest::error::Error& error) = 0;
    virtual void cb_firmware_update_status(types::system::FirmwareUpdateStatus status) = 0;
    virtual void cb_get_15118_ev_certificate_response(std::int32_t connector_id,
                                                      const ocpp::v2::Get15118EVCertificateResponse& response,
                                                      ocpp::v2::CertificateActionEnum certificate_action) = 0;
    virtual std::vector<ocpp::DisplayMessage>
    cb_get_display_message(const ocpp::v2::GetDisplayMessagesRequest& request) = 0;
    virtual ocpp::v2::GetLogResponse cb_get_log_request(const types::system::UploadLogsRequest& request) = 0;
    virtual void cb_hw_capabilities(std::int32_t evse_id,
                                    const types::evse_board_support::HardwareCapabilities& hw_capabilities) = 0;
    virtual ocpp::ReservationCheckStatus
    cb_is_reservation_for_token(std::int32_t evse_id, const ocpp::CiString<255>& idToken,
                                const std::optional<ocpp::CiString<255>>& groupIdToken) = 0;
    virtual bool cb_is_reset_allowed(const std::optional<std::int32_t>& evse_id, ResetType type) = 0;
    virtual void
    cb_iso15118_certificate_request(std::int32_t extensions_id,
                                    const types::iso15118::RequestExiStreamSchema& certificate_request) = 0;
    virtual void cb_log_status(types::system::LogStatus status) = 0;
    virtual void cb_ocpp_messages(const std::string& message, ocpp::MessageDirection direction) = 0;
    virtual bool cb_pause_charging(std::int32_t evse_id) = 0;
    virtual void cb_powermeter(std::int32_t evse_id, const types::powermeter::Powermeter& power_meter) = 0;
    virtual void cb_powermeter_public_key_ocmf(std::int32_t evse_id, const std::string& public_key) = 0;
    virtual void cb_provide_token(const IdToken& id_token) = 0;
    /// \brief Decides whether a remote start request of the CSMS is accepted. Blocks the caller, which is
    /// libocpp's message thread, until the verdict is known.
    virtual RemoteStartVerdict cb_validate_remote_start(const RemoteStartRequest& request) = 0;
    /// \brief Reports the response to a remote start request of the CSMS. Must be called for every request that
    /// was passed to cb_validate_remote_start; a call for any other request is ignored.
    virtual void cb_remote_start_response(bool accepted, const std::optional<ocpp::v2::StatusInfo>& status_info) = 0;
    virtual void cb_ready(std::int32_t evse_id, bool ready) = 0;
    virtual void cb_reservation_update(types::reservation::ReservationUpdateStatus status) = 0;
    virtual ocpp::v2::ReserveNowStatusEnum cb_reserve_now(const ocpp::v2::ReserveNowRequest& request) = 0;
    /// \param resumption keep the transactions for resumption after the reset instead of stopping them
    virtual void cb_reset(const std::optional<const std::int32_t>& evse_id, ResetType type,
                          const std::optional<TransactionResumption>& resumption) = 0;
    virtual bool cb_resume_charging(std::int32_t evse_id) = 0;
    /// \brief Limits on resuming transactions after an unexpected restart, for all EVSEs
    virtual void cb_transaction_resumption_policy(const resume_policy::TransactionResumptionPolicy& policy) = 0;
    virtual void cb_security_event(const ocpp::CiString<50>& event_type,
                                   const std::optional<ocpp::CiString<255>>& tech_info) = 0;
    virtual void cb_service_renegotiation_supported(std::int32_t extensions_id,
                                                    bool service_renegotiation_supported) = 0;
    virtual void cb_session_event(std::int32_t evse_id, types::evse_manager::SessionEvent session_event) = 0;
    virtual void cb_set_charging_profiles() = 0;
    virtual ocpp::v2::SetDisplayMessageResponse
    cb_set_display_message(const std::vector<ocpp::DisplayMessage>& messages) = 0;
    virtual void cb_set_running_cost(const ocpp::RunningCost& running_cost, std::uint32_t number_of_decimals,
                                     const std::optional<std::string>& currency_code) = 0;
    virtual ocpp::v2::RequestStartStopStatusEnum
    cb_stop_transaction(std::int32_t evse_id, types::evse_manager::StopTransactionReason stop_reason) = 0;
    virtual void cb_supported_energy_transfer_modes(
        std::int32_t evse_id,
        const std::vector<types::iso15118::EnergyTransferMode>& supported_energy_transfer_modes) = 0;
    virtual void cb_tariff_message(const types::session_cost::TariffMessage& message) = 0;
    virtual void cb_time_sync(const ocpp::DateTime& current_time) = 0;
    /// transaction_id: CSMS-assigned transaction id; differs from transactionInfo.transactionId (the session id) in
    /// 1.6 mode and is unset while not yet assigned
    /// timestamp: time of the transaction event as reported to the CSMS; taken from the StartTransaction.req or
    /// StopTransaction.req in 1.6 mode, where the fabricated transaction_event carries no time of its own
    virtual void cb_transaction_event(const ocpp::v2::TransactionEventRequest& transaction_event,
                                      const std::optional<std::string>& transaction_id,
                                      const ocpp::DateTime& timestamp) = 0;
    virtual void cb_transaction_event_response(const ocpp::v2::TransactionEventRequest& transaction_event,
                                               const ocpp::v2::TransactionEventResponse& transaction_event_response,
                                               const std::optional<std::string>& transaction_id,
                                               const ocpp::DateTime& timestamp) = 0;
    virtual ocpp::v2::UnlockConnectorResponse cb_unlock_connector(std::int32_t evse_id, std::int32_t connector_id) = 0;
    virtual bool cb_update_allowed_energy_transfer_modes(
        const std::vector<ocpp::v2::EnergyTransferModeEnum>& allowed_energy_transfer_modes,
        const ocpp::CiString<36>& transaction_id) = 0;
    virtual ocpp::v2::UpdateFirmwareResponse
    cb_update_firmware_request(const ocpp::v2::UpdateFirmwareRequest& request) = 0;
    virtual ocpp::v2::SetNetworkProfileStatusEnum
    cb_validate_network_profile(const ocpp::v2::NetworkConnectionProfile& network_connection_profile) = 0;
    virtual void cb_variable_set(const ocpp::v2::SetVariableData& set_variable_data) = 0;
    virtual void cb_waiting_for_external_ready(std::int32_t evse_id, bool ready) = 0;

    /// \returns the mapping loaded from the configured custom error mapping file, or nullptr when no
    ///          file is configured
    virtual std::shared_ptr<const ocpp_module_common::custom_error_mapping::CustomFileErrorMapping>
    custom_error_mapping() const = 0;
    /// \returns whether the errors that make an EVSE inoperative are reported in place of evse_manager/Inoperative
    virtual bool report_causes_of_inoperative() const = 0;
    /// \returns how long an error is held back before it is reported over OCPP 1.6 while the causes of
    ///          evse_manager/Inoperative are reported in its place, see V16ErrorReporter
    virtual std::chrono::milliseconds error_report_hold_time() const = 0;
    virtual void transaction_add(std::int32_t evse_id,
                                 const std::shared_ptr<ocpp_module_common::TransactionData>& transaction_data) = 0;
    virtual std::shared_ptr<ocpp_module_common::TransactionData> transaction_data(std::int32_t evse_id) = 0;
    virtual ocpp_module_common::TxEventEffect transaction_event(std::int32_t evse_id,
                                                                ocpp_module_common::TxEvent tx_event) = 0;
    virtual bool transaction_is_ev_connect_timeout(std::int32_t evse_id,
                                                   std::chrono::seconds ev_connection_timeout) = 0;
    virtual void transaction_reset(std::int32_t evse_id) = 0;
    virtual void update_evcc_id_token(std::int32_t evse, ocpp::v2::IdToken& id_token) = 0;
};

struct GenericChargePointInterface {
    virtual ~GenericChargePointInterface() = default;

    struct NotConfigured : public std::runtime_error {
        using std::runtime_error::runtime_error;
    };

    struct EventInfo {
        std::int32_t event_id;
        std::int32_t evse_id;
        bool event_cleared;
        std::optional<Everest::error::Error> error;
        // the error is still active and was updated
        bool event_updated{false};
        /// id of the event that reported the error this one is a consequence of
        std::optional<std::int32_t> cause_event_id;
    };

    using SessionResult = bool;

    enum class modes_t : std::uint8_t {
        ocpp_1_6_only,
        ocpp_2_only,
        prefer_ocpp_1_6,
        prefer_ocpp_2,
    };

    // ------------------------------------------------------------------------
    // GenericChargePointConfiguration
    virtual std::optional<bool> get_central_contract_validation_allowed() = 0;
    virtual std::optional<bool> get_contract_certificate_installation_enabled() = 0;
    virtual std::optional<bool> get_pnc_enabled() = 0;
    virtual std::optional<std::int32_t> get_ev_connection_timeout() = 0;
    virtual std::optional<std::string> get_master_pass_group_id() = 0;
    virtual std::optional<std::string> get_setpoint_priority() = 0;
    virtual std::optional<std::string> get_tx_start_point() = 0;
    virtual std::optional<std::string> get_tx_stop_point() = 0;

    using ConnectorStructure = std::map<std::int32_t, std::int32_t>;
    using ConnectorStructureV16 = std::map<std::int32_t, std::map<std::int32_t, std::int32_t>>;

    // share_path is the shared directory without the module name
    // e.g. /usr/share/everest/modules
    // the implementation can then add /OCPP or /OCPP201 as required

    struct init_args_t {
        fs::path message_log_path;
        fs::path share_path;
        fs::path v16_chargepoint_config_path;
        fs::path v16_database_path;
        fs::path v16_user_config_path;
        fs::path v2_core_database_path;
        fs::path v2_device_model_config_path;
        fs::path v2_device_model_database_migration_path;
        fs::path v2_device_model_database_path;
        ConnectorStructure evse_connector_structure;
        ConnectorStructureV16 connector_mapping;
        /// \brief The EVerest device model database of earlier versions, taken over at the first start
        fs::path everest_device_model_database_path;
        /// \brief The components EVerest provides. Must outlive the charge point.
        ocpp_module_common::device_model::EverestDeviceModel* everest_device_model{nullptr};
        /// \brief Access to the module configurations shown in the device model; nullptr shows none. Must outlive the
        /// charge point.
        ocpp_module_common::device_model::ConfigServiceAccess* config_service{nullptr};
        /// \brief The owners of the ocpp_device_model connections; nullptr registers none. Must outlive the charge
        /// point.
        ocpp_module_common::device_model::ExternalOwners* external_owners{nullptr};
        std::string v16_ocpp16_key_mappings_path;
        std::int32_t v16_ocpp16_network_config_slot;
        bool v16_enable_legacy_config_migration;
        std::optional<types::charger_information::ChargerInformation> charger_info;
        /// \brief Whether conflicts between the component config and the registrations stop the start
        bool fail_on_device_model_conflicts{false};
    };

    using listener_t = std::function<void(const ocpp::v2::Component& component, const ocpp::v2::Variable& variable,
                                          const std::string& value_current)>;

    virtual void init(init_args_t& args) = 0;
    virtual void set_mode(modes_t new_mode) = 0;

    virtual void connect_websocket() = 0;
    virtual void disconnect_websocket() = 0;
    virtual void set_message_queue_resume_delay(std::chrono::seconds delay) = 0;
    virtual bool restart() = 0;
    /// \param resuming_session_ids session ids of sessions that have been resumed (e.g. after power loss) and whose
    /// transactions shall not be stopped on start (OCPP1.6 only, ignored for OCPP2.x)
    virtual void start(ocpp::v2::BootReasonEnum bootreason, const std::set<std::string>& resuming_session_ids,
                       bool start_connecting) = 0;
    /// \brief Called once after start(), when the session events the EVSEs published before it are processed.
    /// OCPP 2.x ends the transactions restored at startup that no EVSE reported (OCPP 2.1 E17).
    virtual void on_startup_session_events_processed() = 0;
    virtual void stop() = 0;
    /// \brief stop() before a reset that keeps the transactions for resumption
    virtual void stop_keeping_transactions() = 0;
    /// \brief Whether a transaction message waits to be sent or for the response of the CSMS (OCPP 2.x only)
    virtual bool has_pending_transaction_messages() = 0;

    virtual std::optional<ocpp::v2::DataTransferResponse>
    data_transfer_req(const ocpp::v2::DataTransferRequest& request) = 0;

    virtual std::vector<ocpp::v2::EnhancedCompositeSchedule>
    get_all_composite_schedules(std::int32_t duration_s, ocpp::v2::ChargingRateUnitEnum unit) = 0;
    virtual std::vector<ocpp::v2::GetVariableResult>
    get_variables(const std::vector<ocpp::v2::GetVariableData>& get_variable_data_vector) = 0;

    virtual void on_authorized(std::int32_t evse_id, std::int32_t connector_id, const ocpp::v2::IdToken& id_token) = 0;
    virtual ocpp::v2::ChangeAvailabilityResponse
    on_change_availability(const ocpp::v2::ChangeAvailabilityRequest& request) = 0;
    virtual void on_enabled(std::int32_t evse_id, std::int32_t connector_id) = 0;
    virtual void on_ev_charging_needs(const ocpp::v2::NotifyEVChargingNeedsRequest& request) = 0;
    /// \brief Report the limits offered to the EV, the source of the Current.Offered and Power.Offered measurands
    virtual void on_enforced_limits(std::int32_t evse_id, const types::energy::EnforcedLimits& limits) = 0;
    virtual void on_event(const EventInfo& event) = 0;

    virtual void on_event_authorised(std::int32_t evse_id, std::int32_t connector_id,
                                     const types::evse_manager::SessionEvent& session_event) = 0;
    virtual void on_event_deauthorised(std::int32_t evse_id, std::int32_t connector_id,
                                       const types::evse_manager::SessionEvent& session_event) = 0;
    virtual void on_event_disabled(std::int32_t evse_id, std::int32_t connector_id,
                                   const types::evse_manager::SessionEvent& session_event) = 0;
    virtual void on_event_enabled(std::int32_t evse_id, std::int32_t connector_id,
                                  const types::evse_manager::SessionEvent& session_event) = 0;
    virtual void on_event_charging_paused_ev(std::int32_t evse_id, std::int32_t connector_id,
                                             const types::evse_manager::SessionEvent& session_event) = 0;
    virtual void on_event_charging_paused_evse(std::int32_t evse_id, std::int32_t connector_id,
                                               const types::evse_manager::SessionEvent& session_event) = 0;
    virtual void on_event_charging_started(std::int32_t evse_id, std::int32_t connector_id,
                                           const types::evse_manager::SessionEvent& session_event) = 0;
    virtual void on_event_plugin_timeout(std::int32_t evse_id, std::int32_t connector_id,
                                         const types::evse_manager::SessionEvent& session_event) = 0;
    virtual void on_event_reservation_end(std::int32_t evse_id, std::int32_t connector_id,
                                          const types::evse_manager::SessionEvent& session_event) = 0;
    virtual void on_event_reservation_start(std::int32_t evse_id, std::int32_t connector_id,
                                            const types::evse_manager::SessionEvent& session_event) = 0;
    virtual void on_event_session_finished(std::int32_t evse_id, std::int32_t connector_id,
                                           const types::evse_manager::SessionEvent& session_event) = 0;
    virtual void on_event_session_resumed(std::int32_t evse_id, std::int32_t connector_id,
                                          const types::evse_manager::SessionEvent& session_event) = 0;
    virtual void on_event_transaction_resumed(std::int32_t evse_id, std::int32_t connector_id,
                                              const types::evse_manager::SessionEvent& session_event) = 0;
    virtual SessionResult on_event_session_started(std::int32_t evse_id, std::int32_t connector_id,
                                                   const types::evse_manager::SessionEvent& session_event) = 0;
    virtual void on_event_switching_phases(std::int32_t evse_id, std::int32_t connector_id,
                                           const types::evse_manager::SessionEvent& session_event) = 0;
    virtual void on_event_transaction_finished(std::int32_t evse_id, std::int32_t connector_id,
                                               const types::evse_manager::SessionEvent& session_event) = 0;
    virtual SessionResult on_event_transaction_started(std::int32_t evse_id, std::int32_t connector_id,
                                                       const types::evse_manager::SessionEvent& session_event) = 0;

    virtual void on_fault_cleared(std::int32_t evse_id, std::int32_t connector_id) = 0;
    virtual void on_faulted(std::int32_t evse_id, std::int32_t connector_id) = 0;
    virtual void
    on_firmware_update_status_notification(std::int32_t request_id, ocpp::v2::FirmwareStatusEnum firmware_update_status,
                                           std::optional<bool> disable_connectors_during_install = std::nullopt) = 0;
    virtual void on_get_15118_ev_certificate_request(std::int32_t extensions_id,
                                                     const ocpp::v2::Get15118EVCertificateRequest& request) = 0;
    virtual void on_log_status_notification(ocpp::v2::UploadLogStatusEnum status, std::int32_t requestId) = 0;
    virtual void on_meter_value(std::int32_t evse_id, std::optional<float> soc,
                                const types::powermeter::Powermeter& power_meter) = 0;
    /// \brief Forward a DER grid-event alarm to the CSMS as a NotifyDERAlarm. No-op in OCPP 1.6 mode.
    virtual void on_der_alarm(const ocpp::v21::NotifyDERAlarmRequest& request) = 0;
    /// \brief Re-emit the current active DER directive set through the der_active_directives_callback. No-op
    /// in OCPP 1.6 mode.
    virtual void on_der_republish_active_directives() = 0;
    virtual void on_reservation_status(std::int32_t reservation_id, ocpp::v2::ReservationUpdateStatusEnum status) = 0;
    virtual void on_security_event(const ocpp::CiString<50>& event_type,
                                   const std::optional<ocpp::CiString<255>>& tech_info,
                                   const std::optional<bool>& critical,
                                   const std::optional<ocpp::DateTime>& timestamp) = 0;
    virtual void on_unavailable(std::int32_t evse_id, std::int32_t connector_id) = 0;

    virtual void register_variable_listener(const ocpp::v2::Component& component, const ocpp::v2::Variable& variable,
                                            listener_t listener) = 0;
    /// \brief Resolve a requested (possibly legacy key-only) addressing form to the canonical CV;
    ///        nullopt when no canonical form exists
    virtual std::optional<ocpp::v2::ComponentVariable> resolve_to_canonical(const ocpp::v2::Component& component,
                                                                            const ocpp::v2::Variable& variable) = 0;
    virtual bool set_powermeter_public_key(std::int32_t connector, const std::string& public_key_pem) = 0;
    virtual std::vector<SetVariableOutcome>
    set_variables(const std::vector<ocpp::v2::SetVariableData>& set_variable_data_vector,
                  const std::string& source) = 0;

    virtual ocpp::v2::AuthorizeResponse validate_token(const types::authorization::ProvidedIdToken& provided_token) = 0;
};

} // namespace ocpp_multi
