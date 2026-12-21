// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include "generic_chargepoint_interface.hpp"
#include "ocpp_module_common_aliases.hpp"
#include "offered_limits.hpp"

#include <atomic>
#include <map>
#include <optional>

#include <everest/conversions/ocpp/evse_security_ocpp.hpp>
#include <everest/ocpp_module_common/device_model/device_model_registrations.hpp>
#include <everest/ocpp_module_common/transaction_handler.hpp>
#include <everest/util/async/monitor.hpp>
#include <ocpp/v2/device_model.hpp>

namespace ocpp_multi {

class ChargePointV2 : public GenericChargePointInterface {
private:
    using ResetType = ocpp_multi::GenericChargePointCallbacks::ResetType;

    std::shared_ptr<EvseSecurity> m_evse_security;
    ocpp_multi::GenericChargePointCallbacks* m_callbacks_ptr{nullptr};
    std::shared_ptr<ocpp::v2::DeviceModel> m_device_model;
    // With m_device_model: end_device_model_registrations() ends them before that device model is replaced or
    // destroyed
    ocpp_module_common::device_model::DeviceModelRegistrations m_device_model_registrations;
    // interface type so unit tests can inject a mock; init() creates the real ocpp::v2::ChargePoint
    std::unique_ptr<ocpp::v2::ChargePointInterface> m_charge_point;
    // written from command threads (register_variable_listener), read from libocpp callback thread
    everest::lib::util::monitor<listener_t> m_variable_listener;
    OfferedLimitsCache m_offered_limits;
    // version of the current CSMS connection, Unknown while not connected
    std::atomic<ocpp::OcppProtocolVersion> m_connected_ocpp_version{ocpp::OcppProtocolVersion::Unknown};
    std::atomic<ocpp::v2::BootReasonEnum> m_boot_reason{ocpp::v2::BootReasonEnum::Unknown};
    // latest imported energy per EVSE, the value of the signed records of an interrupted transaction
    everest::lib::util::monitor<std::map<std::int32_t, float>> m_latest_energy_import_Wh;

    void check_configured(const std::string_view& fn);
    /// \brief Ends the registrations with the device model and destroys the charge point, before the device model is
    /// replaced or destroyed. The registrations end first: the device model keeps the variable listeners of the charge
    /// point, which a value reported afterwards would reach after its destruction.
    void end_device_model_registrations() {
        m_device_model_registrations.end();
        m_charge_point.reset();
    }

    void cb_default_price(const std::vector<ocpp::DisplayMessageContent>& messages);
    ocpp::v2::GetLogResponse cb_get_log_request(const ocpp::v2::GetLogRequest& request);
    bool cb_is_reset_allowed(const std::optional<const std::int32_t>& evse_id, const ocpp::v2::ResetEnum& type);
    void cb_remote_start_transaction(const ocpp::v2::RequestStartTransactionRequest& request,
                                     bool authorize_remote_start,
                                     const ocpp::v2::RequestStartTransactionResponse& response);
    ocpp::v2::RemoteStartValidationResult
    cb_validate_remote_start(const ocpp::v2::RequestStartTransactionRequest& request);
    void cb_reset(const std::optional<const std::int32_t>& evse_id, const ocpp::v2::ResetEnum& type);
    ocpp::v2::RequestStartStopStatusEnum cb_stop_transaction(std::int32_t evse_id,
                                                             const ocpp::v2::ReasonEnum& stop_reason);
    void cb_tariff_message(const ocpp::TariffMessage& message);
    void cb_variable_listener(const std::unordered_map<std::int64_t, ocpp::v2::VariableMonitoringMeta>& monitors,
                              const ocpp::v2::Component& component, const ocpp::v2::Variable& variable,
                              const ocpp::v2::VariableCharacteristics& characteristics,
                              const ocpp::v2::VariableAttribute& attribute, const std::string& value_previous,
                              const std::string& value_current);

    std::optional<bool> get_bool(const ocpp::v2::Component& component_id, const ocpp::v2::Variable& variable_id,
                                 ocpp::v2::AttributeEnum attribute_enum);
    std::optional<std::int32_t> get_int32(const ocpp::v2::Component& component_id,
                                          const ocpp::v2::Variable& variable_id,
                                          ocpp::v2::AttributeEnum attribute_enum);
    std::optional<std::string> get_string(const ocpp::v2::Component& component_id,
                                          const ocpp::v2::Variable& variable_id,
                                          ocpp::v2::AttributeEnum attribute_enum);
    // Actual value of a boolean variable, false if absent
    bool get_bool_variable(const ocpp::v2::ComponentVariable& component_variable);
    // OCPP 2.1 transaction resumption (B13, E17) is enabled by TxCtrlr.ResumptionTimeout > 0
    bool ocpp21_resumption_enabled();
    static bool is_resumption_policy_variable(const ocpp::v2::Component& component, const ocpp::v2::Variable& variable);
    // E17: EvseManager decides at the next startup, before the CSMS is connected, whether a transaction is resumed
    void send_transaction_resumption_policy();

    void process_tx_event_effect(std::int32_t evse_id, module::TxEventEffect tx_event_effect,
                                 const types::evse_manager::SessionEvent& session_event);

    // OCPP 2.1 E17: the transaction libocpp restored at startup on the EVSE, until it is resumed or ended
    std::optional<ocpp::v2::RestoredTransaction> get_restored_transaction(std::int32_t evse_id);
    std::optional<ocpp::v2::MeterValue>
    signed_interruption_values(std::int32_t evse_id,
                               const types::evse_manager::TransactionResumed& transaction_resumed);

public:
    explicit ChargePointV2(ocpp_multi::GenericChargePointCallbacks& callbacks, evse_securityIntf& security) :
        m_evse_security(std::make_unique<EvseSecurity>(security)), m_callbacks_ptr(&callbacks) {
    }
    ~ChargePointV2() {
        end_device_model_registrations();
    }
    ChargePointV2(const ChargePointV2&) = delete;
    ChargePointV2& operator=(const ChargePointV2&) = delete;
    ChargePointV2(ChargePointV2&&) = delete;
    ChargePointV2& operator=(ChargePointV2&&) = delete;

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
    void on_startup_session_events_processed() override;
    void stop() override;
    void stop_keeping_transactions() override;
    bool has_pending_transaction_messages() override;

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
    void on_event_transaction_resumed(std::int32_t evse_id, std::int32_t connector_id,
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

protected:
    // Access for unit tests
    /// \param event must carry an error
    ocpp::v2::EventData convert_error(const EventInfo& event);
    ocpp::v2::Callbacks configure_callbacks();
    void set_charge_point(std::unique_ptr<ocpp::v2::ChargePointInterface> charge_point) {
        m_charge_point = std::move(charge_point);
    }
};

} // namespace ocpp_multi
