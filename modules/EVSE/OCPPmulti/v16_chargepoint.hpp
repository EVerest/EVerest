// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include "generic_chargepoint_interface.hpp"
#include "ocpp/v2/ocpp_types.hpp"
#include "offered_limits.hpp"
#include "v16_error_reporter.hpp"
#include "v16_key_binder.hpp"
#include "v16_variable_access.hpp"

#include <everest/conversions/ocpp/evse_security_ocpp.hpp>
#include <everest/ocpp_module_common/device_model/device_model_registrations.hpp>
#include <everest/util/async/monitor.hpp>
#include <ocpp/v16/charge_point_configuration_devicemodel.hpp>
#include <ocpp/v16/variable_resolver.hpp>
#include <ocpp/v2/comparators.hpp>

#include <functional>
#include <optional>
#include <set>
#include <utility>

namespace ocpp_multi {

class ChargePointV16 : public GenericChargePointInterface {
private:
    std::shared_ptr<EvseSecurity> m_evse_security;
    // declared before m_variable_access, which holds a reference to the configuration's resolver
    std::unique_ptr<ocpp::v16::ChargePointConfigurationDeviceModel> m_charge_point_configuration;
    // used by m_device_model_registrations, maps into the resolver of m_charge_point_configuration
    std::unique_ptr<V16KeyBinder> m_key_binder;
    // With the device model of m_charge_point_configuration: end_device_model_registrations() ends them before that
    // device model is replaced or destroyed
    ocpp_module_common::device_model::DeviceModelRegistrations m_device_model_registrations;
    std::optional<V16VariableAccess> m_variable_access;
    std::unique_ptr<ocpp::v16::ChargePoint> m_charge_point;
    // after m_charge_point: held errors are reported to it
    V16ErrorReporter m_error_reporter{
        [this](const Everest::error::Error& error) { return convert_error(error); },
        [this](const Everest::error::Error& error) { return convert_blocking_error(error); }};
    ocpp_multi::GenericChargePointCallbacks* m_callbacks_ptr{nullptr};

    // written from command threads (register_variable_listener), read from libocpp callback thread
    everest::lib::util::monitor<listener_t> m_variable_listener;
    // the variables passed to register_variable_listener, whose OCPP 1.6 key may be mapped only later
    everest::lib::util::monitor<std::set<std::pair<ocpp::v2::Component, ocpp::v2::Variable>>> m_monitored_variables;
    ConnectorStructureV16 m_connector_mapping;
    OfferedLimitsCache m_offered_limits;

    struct evse_connector_t {
        std::int32_t evse_id;      // EVerest EVSE id
        std::int32_t connector_id; // EVerest connector id within that EVSE
    };
    // reverse of m_connector_mapping: OCPP 1.6 connector id -> EVerest EVSE/connector.
    // Filled in init(), read-only afterwards.
    std::map<std::int32_t, evse_connector_t> m_ocpp_connector_to_evse;

    struct config_info_t {
        const std::string& chargepoint_config_path;
        const std::string& message_log_path;
        const std::string& ocpp_share_path;
        const std::string& sql_init_path;
        const std::string& user_config_path;
        std::uint32_t number_of_connectors; // r_evse_manager.size();
        // Device-model database/migration/config paths shared with the OCPP 2.x path.
        std::string device_model_database_path;
        std::string device_model_database_migration_path;
        std::string device_model_config_path;
        std::string ocpp16_key_mappings_path;
        std::int32_t ocpp16_network_config_slot;
        bool enable_legacy_config_migration;
        // EVerest device model database of earlier versions, taken over at the first start
        std::string everest_device_model_database_path;
        bool fail_on_device_model_conflicts;
    };

    void check_configured(const std::string_view& fn);
    /// \brief Ends the registrations with the device model and destroys the charge point, before the device model is
    /// replaced or destroyed. The registrations end first: a value reported afterwards would reach the variable
    /// listeners of the destroyed charge point.
    void end_device_model_registrations() {
        m_device_model_registrations.end();
        m_error_reporter.reset();
        m_charge_point.reset();
    }
    void configure_callbacks();
    void configure_data_model(const config_info_t& config,
                              ocpp_module_common::device_model::EverestDeviceModel* everest_device_model,
                              ocpp_module_common::device_model::ConfigServiceAccess* config_service,
                              ocpp_module_common::device_model::ExternalOwners* external_owners);
    std::optional<evse_connector_t> evse_from_ocpp_connector(std::int32_t ocpp_connector_id) const;

    void cb_boot_notification_response(const ocpp::v16::BootNotificationResponse& boot_notification_response);
    void cb_connection_state_changed(bool is_connected, int configuration_slot,
                                     const ocpp::v2::NetworkConnectionProfile& network_connection_profile);
    ocpp::v16::DataTransferResponse cb_data_transfer(const ocpp::v16::DataTransferRequest& request);
    void cb_default_price(const ocpp::TariffMessage& message);
    bool cb_disable_evse(std::int32_t ocpp_connector_id);
    bool cb_enable_evse(std::int32_t ocpp_connector_id);
    void cb_generic_configuration_key_changed(const ocpp::v16::KeyValue& key_value);
    bool cb_is_reset_allowed(const ocpp::v16::ResetType& reset_type);
    ocpp::ReservationCheckStatus cb_is_token_reserved_for_connector(std::int32_t ocpp_connector_id,
                                                                    const std::string& id_token);
    void cb_provide_token(const std::string& id_token, std::vector<std::int32_t> referenced_connectors,
                          bool prevalidated);
    ocpp::v16::RemoteStartStopStatus cb_validate_remote_start(const ocpp::v16::RemoteStartTransactionRequest& request);
    ocpp::v16::ReservationStatus cb_reserve_now(std::int32_t reservation_id, std::int32_t ocpp_connector_id,
                                                ocpp::DateTime expiryDate, ocpp::CiString<20> idTag,
                                                std::optional<ocpp::CiString<20>> parent_id);
    void cb_reset(const ocpp::v16::ResetType& reset_type);
    ocpp::v16::DataTransferResponse cb_session_cost(const ocpp::RunningCost& running_cost,
                                                    std::uint32_t number_of_decimals);
    ocpp::v16::DataTransferResponse cb_set_display_message(const std::vector<ocpp::DisplayMessage>& messages);
    void cb_set_system_time(const std::string& system_time);
    ocpp::v16::UpdateFirmwareStatusEnumType cb_signed_update_firmware(ocpp::v16::SignedUpdateFirmwareRequest msg);
    bool cb_stop_transaction(std::int32_t ocpp_connector_id, ocpp::v16::Reason reason);
    ocpp::v16::DataTransferResponse cb_tariff_message(const ocpp::TariffMessage& message);
    void cb_transaction_started(const std::string& session_id, const ocpp::v16::StartTransactionRequest& request);
    void cb_transaction_stopped(const std::string& session_id, std::int32_t ocpp_connector_id,
                                const ocpp::v16::StopTransactionRequest& request);
    void cb_transaction_updated(const std::string& session_id, const ocpp::v16::StartTransactionRequest& request,
                                const ocpp::v16::StartTransactionResponse& response);
    ocpp::v16::UnlockStatus cb_unlock_connector(std::int32_t ocpp_connector_id);
    void cb_update_firmware(ocpp::v16::UpdateFirmwareRequest msg);
    ocpp::v16::GetLogResponse cb_upload_diagnostics(const ocpp::v16::GetDiagnosticsRequest& request);
    ocpp::v16::GetLogResponse cb_upload_logs(ocpp::v16::GetLogRequest request);
    void cb_variable_listener(const ocpp::v16::KeyValue& key_value);

    ocpp::v2::AuthorizeResponse validate_pnc(const types::authorization::ProvidedIdToken& provided_token);
    ocpp::v2::AuthorizeResponse validate_standard(const types::authorization::ProvidedIdToken& provided_token);

public:
    explicit ChargePointV16(ocpp_multi::GenericChargePointCallbacks& callbacks, evse_securityIntf& security) :
        m_evse_security(std::make_unique<EvseSecurity>(security)), m_callbacks_ptr(&callbacks) {
    }
    ~ChargePointV16() {
        end_device_model_registrations();
    }
    ChargePointV16(const ChargePointV16&) = delete;
    ChargePointV16& operator=(const ChargePointV16&) = delete;
    ChargePointV16(ChargePointV16&&) = delete;
    ChargePointV16& operator=(ChargePointV16&&) = delete;

    // ------------------------------------------------------------------------
    // GenericChargePointConfiguration

    std::optional<bool> get_central_contract_validation_allowed() override;
    std::optional<bool> get_contract_certificate_installation_enabled() override;
    std::optional<bool> get_pnc_enabled() override;
    std::optional<std::int32_t> get_ev_connection_timeout() override;
    std::optional<std::string> get_setpoint_priority() override;
    std::optional<std::string> get_master_pass_group_id() override;
    std::optional<std::string> get_tx_start_point() override;
    std::optional<std::string> get_tx_stop_point() override;

    void init(init_args_t& args) override;
    void set_mode(modes_t new_mode) override {
    }

    void connect_websocket() override;
    void disconnect_websocket() override;
    void set_message_queue_resume_delay(std::chrono::seconds delay) override;
    bool restart() override;
    void start(ocpp::v2::BootReasonEnum bootreason, const std::set<std::string>& resuming_session_ids,
               bool start_connecting) override;
    void stop() override;

    std::optional<ocpp::v2::DataTransferResponse>
    data_transfer_req(const ocpp::v2::DataTransferRequest& request) override;

    std::vector<ocpp::v2::EnhancedCompositeSchedule>
    get_all_composite_schedules(std::int32_t duration_s, ocpp::v2::ChargingRateUnitEnum unit) override;
    std::vector<ocpp::v2::GetVariableResult>
    get_variables(const std::vector<ocpp::v2::GetVariableData>& get_variable_data_vector) override;

    void on_authorized(std::int32_t evse_id, std::int32_t connector_id, const ocpp::v2::IdToken& id_token) override;
    ocpp::v2::ChangeAvailabilityResponse
    on_change_availability(const ocpp::v2::ChangeAvailabilityRequest& request) override;
    void on_enabled(std::int32_t evse_id, std::int32_t connector_id) override;
    void on_notify_info(const types::ocpp::NotifyInfoRequest& request, std::int32_t event_id) override;
    void on_ev_charging_needs(const ocpp::v2::NotifyEVChargingNeedsRequest& request) override;
    void on_enforced_limits(std::int32_t evse_id, const types::energy::EnforcedLimits& limits) override;
    void on_event(const EventInfo& event) override;

    void on_event_authorised(std::int32_t evse_id, std::int32_t connector_id,
                             const types::evse_manager::SessionEvent& session_event) override;
    void on_event_deauthorised(std::int32_t evse_id, std::int32_t connector_id,
                               const types::evse_manager::SessionEvent& session_event) override;
    void on_event_disabled(std::int32_t evse_id, std::int32_t connector_id,
                           const types::evse_manager::SessionEvent& session_event) override;
    void on_event_enabled(std::int32_t evse_id, std::int32_t connector_id,
                          const types::evse_manager::SessionEvent& session_event) override;
    void on_event_charging_paused_ev(std::int32_t evse_id, std::int32_t connector_id,
                                     const types::evse_manager::SessionEvent& session_event) override;
    void on_event_charging_paused_evse(std::int32_t evse_id, std::int32_t connector_id,
                                       const types::evse_manager::SessionEvent& session_event) override;
    void on_event_charging_started(std::int32_t evse_id, std::int32_t connector_id,
                                   const types::evse_manager::SessionEvent& session_event) override;
    void on_event_plugin_timeout(std::int32_t evse_id, std::int32_t connector_id,
                                 const types::evse_manager::SessionEvent& session_event) override;
    void on_event_reservation_end(std::int32_t evse_id, std::int32_t connector_id,
                                  const types::evse_manager::SessionEvent& session_event) override;
    void on_event_reservation_start(std::int32_t evse_id, std::int32_t connector_id,
                                    const types::evse_manager::SessionEvent& session_event) override;
    void on_event_session_finished(std::int32_t evse_id, std::int32_t connector_id,
                                   const types::evse_manager::SessionEvent& session_event) override;
    void on_event_session_resumed(std::int32_t evse_id, std::int32_t connector_id,
                                  const types::evse_manager::SessionEvent& session_event) override;
    SessionResult on_event_session_started(std::int32_t evse_id, std::int32_t connector_id,
                                           const types::evse_manager::SessionEvent& session_event) override;
    void on_event_switching_phases(std::int32_t evse_id, std::int32_t connector_id,
                                   const types::evse_manager::SessionEvent& session_event) override;
    void on_event_transaction_finished(std::int32_t evse_id, std::int32_t connector_id,
                                       const types::evse_manager::SessionEvent& session_event) override;
    SessionResult on_event_transaction_started(std::int32_t evse_id, std::int32_t connector_id,
                                               const types::evse_manager::SessionEvent& session_event) override;

    void on_fault_cleared(std::int32_t evse_id, std::int32_t connector_id) override;
    void on_faulted(std::int32_t evse_id, std::int32_t connector_id) override;
    void on_firmware_update_status_notification(
        std::int32_t request_id, ocpp::v2::FirmwareStatusEnum firmware_update_status,
        std::optional<bool> disable_connectors_during_install = std::nullopt) override;
    void on_get_15118_ev_certificate_request(std::int32_t extensions_id,
                                             const ocpp::v2::Get15118EVCertificateRequest& request) override;
    void on_log_status_notification(ocpp::v2::UploadLogStatusEnum status, std::int32_t requestId) override;
    void on_meter_value(std::int32_t evse_id, std::optional<float> soc,
                        const types::powermeter::Powermeter& power_meter) override;
    void on_der_alarm(const ocpp::v21::NotifyDERAlarmRequest& request) override;
    void on_der_republish_active_directives() override;
    void on_reservation_status(std::int32_t reservation_id, ocpp::v2::ReservationUpdateStatusEnum status) override;
    void on_security_event(const ocpp::CiString<50>& event_type, const std::optional<ocpp::CiString<255>>& tech_info,
                           const std::optional<bool>& critical,
                           const std::optional<ocpp::DateTime>& timestamp) override;
    void on_unavailable(std::int32_t evse_id, std::int32_t connector_id) override;

    void register_variable_listener(const ocpp::v2::Component& component, const ocpp::v2::Variable& variable,
                                    listener_t listener) override;
    std::optional<ocpp::v2::ComponentVariable> resolve_to_canonical(const ocpp::v2::Component& component,
                                                                    const ocpp::v2::Variable& variable) override;
    bool set_powermeter_public_key(std::int32_t connector, const std::string& public_key_pem) override;
    std::vector<SetVariableOutcome>
    set_variables(const std::vector<ocpp::v2::SetVariableData>& set_variable_data_vector,
                  const std::string& source) override;

    ocpp::v2::AuthorizeResponse validate_token(const types::authorization::ProvidedIdToken& provided_token) override;

    static std::optional<ocpp::CiString<50>>
    encode_pause_reasons(const std::optional<types::evse_manager::ChargingPausedEVSEReasons>& reasons);

protected:
    // Access for unit tests
    ocpp::v16::ErrorInfo convert_error(const Everest::error::Error& error);
    /// \returns the fields \p error is reported with as the fault of its EVSE: info names it as the cause unless its
    ///          custom error mapping entry sets info
    ocpp::v16::ErrorInfo convert_blocking_error(const Everest::error::Error& error);
    using error_raised_t = std::function<void(std::int32_t, const ocpp::v16::ErrorInfo&)>;
    using error_cleared_t = std::function<void(std::int32_t, const std::string&)>;
    void dispatch_error_event(const EventInfo& event, const error_raised_t& raised, const error_raised_t& updated,
                              const error_cleared_t& cleared);
    /// \brief Reports the active errors again: libocpp forgets its errors when it is started
    void replay_errors();
    V16ErrorReporter::Mode error_report_mode() const;
    using info_sender_t = std::function<void(std::int32_t, const ocpp::CiString<50>&)>;
    /// \brief Calls \p send for the OCPP 1.6 connector \p request addresses
    void dispatch_notify_info(const types::ocpp::NotifyInfoRequest& request, const info_sender_t& send);
    void set_connector_mapping(ConnectorStructureV16 connector_mapping) {
        m_connector_mapping = std::move(connector_mapping);
    }
};

} // namespace ocpp_multi
