// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include "generic_chargepoint_interface.hpp"
#include "grid_support/grid_support_state.hpp"
#include "ocpp_module_common_aliases.hpp"

#include <generated/interfaces/auth/Interface.hpp>
#include <generated/interfaces/auth_token_provider/Implementation.hpp>
#include <generated/interfaces/auth_token_validator/Implementation.hpp>
#include <generated/interfaces/charger_information/Interface.hpp>
#include <generated/interfaces/display_message/Interface.hpp>
#include <generated/interfaces/evse_manager/Interface.hpp>
#include <generated/interfaces/evse_security/Interface.hpp>
#include <generated/interfaces/external_energy_limits/Interface.hpp>
#include <generated/interfaces/grid_support/Interface.hpp>
#include <generated/interfaces/iso15118_extensions/Interface.hpp>
#include <generated/interfaces/ocpp/Implementation.hpp>
#include <generated/interfaces/ocpp_1_6_charge_point/Implementation.hpp>
#include <generated/interfaces/ocpp_data_transfer/Implementation.hpp>
#include <generated/interfaces/ocpp_data_transfer/Interface.hpp>
#include <generated/interfaces/ocpp_device_model/Interface.hpp>

#include <everest/util/async/monitor.hpp>
#include <generated/interfaces/reservation/Interface.hpp>
#include <generated/interfaces/session_cost/Implementation.hpp>
#include <generated/interfaces/system/Interface.hpp>

#include <ocpp/v2/messages/BootNotification.hpp>
#include <ocpp/v2/messages/ClearDisplayMessage.hpp>
#include <ocpp/v2/messages/DataTransfer.hpp>
#include <ocpp/v2/messages/Get15118EVCertificate.hpp>
#include <ocpp/v2/messages/GetDisplayMessages.hpp>
#include <ocpp/v2/messages/GetLog.hpp>
#include <ocpp/v2/messages/NotifyEVChargingNeeds.hpp>
#include <ocpp/v2/messages/RequestStartTransaction.hpp>
#include <ocpp/v2/messages/ReserveNow.hpp>
#include <ocpp/v2/messages/SetDisplayMessage.hpp>
#include <ocpp/v2/messages/TransactionEvent.hpp>
#include <ocpp/v2/messages/UnlockConnector.hpp>
#include <ocpp/v2/messages/UpdateFirmware.hpp>
#include <ocpp/v21/messages/NotifyDERAlarm.hpp>
#include <ocpp/v21/messages/SetDERControl.hpp>

#include <everest/ocpp_module_common/device_model/everest_device_model.hpp>
#include <everest/ocpp_module_common/device_model/external_owners.hpp>
#include <everest/ocpp_module_common/error_handling.hpp>
#include <everest/ocpp_module_common/transaction_handler.hpp>

#include <deque>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <queue>
#include <set>
#include <thread>
#include <utility>
#include <variant>

namespace module {
struct Conf;
}

namespace ocpp_multi {

/// \brief Access module required and provided interfaces
///
/// Access to module interfaces is via this interface to aid unit testing
struct GenericOcppInterface {
    virtual ~GenericOcppInterface() = default;

    struct provides_t {
        auth_token_validatorImplBase& auth_validator;
        auth_token_providerImplBase& auth_provider;
        ocpp_data_transferImplBase& data_transfer;
        ocppImplBase& ocpp_generic;
        session_costImplBase& session_cost;
    };

    struct requires_t {
        authIntf& auth;
        const std::vector<std::unique_ptr<charger_informationIntf>>& charger_information;
        const std::vector<std::unique_ptr<ocpp_data_transferIntf>>& data_transfer;
        const std::vector<std::unique_ptr<display_messageIntf>>& display_message;
        const std::vector<std::unique_ptr<ocpp_device_modelIntf>>& device_model;
        const std::vector<std::unique_ptr<external_energy_limitsIntf>>& evse_energy_sink;
        const std::vector<std::unique_ptr<evse_managerIntf>>& evse_manager;
        const std::vector<std::unique_ptr<iso15118_extensionsIntf>>& extensions_15118;
        const std::vector<std::unique_ptr<grid_supportIntf>>& grid_support;
        const std::vector<std::unique_ptr<reservationIntf>>& reservation;
        evse_securityIntf& security;
        systemIntf& system;
    };

    // auth_provider
    // auth_validator
    virtual types::authorization::ValidationResult
    handle_validate_token(const types::authorization::ProvidedIdToken& provided_token) = 0;
    // data_transfer
    virtual types::ocpp::DataTransferResponse handle_data_transfer(const types::ocpp::DataTransferRequest& request) = 0;
    // ocpp_generic
    virtual bool handle_stop() = 0;
    virtual bool handle_restart() = 0;
    virtual void handle_security_event(const types::ocpp::SecurityEvent& event) = 0;
    virtual std::vector<types::ocpp::GetVariableResult>
    handle_get_variables(const std::vector<types::ocpp::GetVariableRequest>& requests) = 0;
    virtual std::vector<types::ocpp::SetVariableResult>
    handle_set_variables(const std::vector<types::ocpp::SetVariableRequest>& requests, const std::string& source) = 0;
    virtual types::ocpp::ChangeAvailabilityResponse
    handle_change_availability(const types::ocpp::ChangeAvailabilityRequest& request) = 0;
    virtual void handle_monitor_variables(const std::vector<types::ocpp::ComponentVariable>& component_variables) = 0;
    virtual std::vector<types::ocpp::GetVariableResult>
    handle_monitor_and_get_variables(const std::vector<types::ocpp::ComponentVariable>& component_variables) = 0;
    virtual bool handle_remote_start_verdict(const types::ocpp::RemoteStartValidationResponse& verdict) = 0;
    // session cost
};

/// \brief Access configuration Interface
///
/// Access to configuration is via this interface to aid unit testing and also
/// to support locking if any of the configuration items become read-write
struct ConfigInterface {
    virtual ~ConfigInterface() = default;

    [[nodiscard]] virtual std::string getChargePointConfigPath() const = 0;
    [[nodiscard]] virtual int getCompositeScheduleIntervalS() const = 0;
    [[nodiscard]] virtual std::string getCoreDatabasePath() const = 0;
    [[nodiscard]] virtual std::string getCustomErrorMappingPath() const = 0;
    [[nodiscard]] virtual std::string getDatabasePath() const = 0;
    [[nodiscard]] virtual int getDelayOcppStart() const = 0;
    [[nodiscard]] virtual int getErrorReportHoldTimeMs() const = 0;
    [[nodiscard]] virtual bool getReportInoperativeError() const = 0;
    [[nodiscard]] virtual bool getDelegateNetworkConfigurationToSystem() const = 0;
    [[nodiscard]] virtual std::string getOcpp16KeyMappingsPath() const = 0;
    [[nodiscard]] virtual std::string getDeviceModelConfigPath() const = 0;
    [[nodiscard]] virtual std::string getDeviceModelDatabasePath() const = 0;
    [[nodiscard]] virtual std::string getDeviceModelDatabaseMigrationPath() const = 0;
    [[nodiscard]] virtual bool getEnableExternalWebsocketControl() const = 0;
    [[nodiscard]] virtual bool getEnableLegacyConfigMigration() const = 0;
    [[nodiscard]] virtual int getOcpp16NetworkConfigSlot() const = 0;
    [[nodiscard]] virtual std::string getEverestDeviceModelDatabasePath() const = 0;
    [[nodiscard]] virtual bool getFailOnDeviceModelConflicts() const = 0;
    [[nodiscard]] virtual int getGridSupportHeartbeatS() const = 0;
    [[nodiscard]] virtual std::string getMessageLogPath() const = 0;
    [[nodiscard]] virtual int getMessageQueueResumeDelay() const = 0;
    [[nodiscard]] virtual bool getRemoteStartValidationEnabled() const = 0;
    [[nodiscard]] virtual int getRemoteStartValidationTimeoutMs() const = 0;
    [[nodiscard]] virtual int getRequestCompositeScheduleDurationS() const = 0;
    [[nodiscard]] virtual std::string getRequestCompositeScheduleUnit() const = 0;
    [[nodiscard]] virtual int getResetStopDelay() const = 0;
    [[nodiscard]] virtual std::string getUserConfigPath() const = 0;
};

/// \brief The device model objects that the charge points refer to. GenericOcpp creates them in ready(). Their owner
/// declares them before the charge point, so that they outlive it.
struct DeviceModelSources {
    // thread safe - used by libocpp and GenericOcpp
    std::unique_ptr<module::device_model::EverestDeviceModel> everest_device_model;
    std::unique_ptr<module::device_model::ConfigServiceAccess> config_service_access;
    // thread safe - the owners of the ocpp_device_model connections, created in init()
    std::unique_ptr<module::device_model::ExternalOwners> external_owners;
};

class GenericOcpp : public GenericOcppInterface, public GenericChargePointCallbacks {
public:
    using MonitorListEntry = std::pair<ocpp::v2::Component, ocpp::v2::Variable>;
    // canonical CV -> requested addressing form (canonical or legacy key-only); one event echo per form
    using MonitorList = std::multimap<MonitorListEntry, types::ocpp::ComponentVariable>;
    using ConnectorMap = std::map<std::int32_t, std::int32_t>;
    using EventInfo = GenericChargePointInterface::EventInfo;

private:
    struct powermeter_t {
        std::optional<float> state_of_charge;
        std::optional<types::powermeter::Powermeter> meter;
        std::optional<std::string> public_key;
    };

    using Event = std::variant<std::monostate, types::evse_manager::SessionEvent, EventInfo, powermeter_t,
                               types::system::FirmwareUpdateStatus, types::system::LogStatus,
                               types::reservation::ReservationUpdateStatus>;
    using EventQueue = std::map<std::int32_t, std::queue<Event>>;

    // member variables that don't require a mutex
    GenericChargePointInterface& mv_charge_point;
    const ModuleInfo& mv_info;
    ConfigInterface& mv_config;
    provides_t mv_provides;
    requires_t mv_requires;
    DeviceModelSources& mv_device_model_sources;
    std::shared_ptr<const module::custom_error_mapping::CustomFileErrorMapping> mv_custom_error_mapping;
    std::filesystem::path mv_custom_error_mapping_path;

    std::atomic<std::int32_t> mv_event_id_counter{0};
    std::atomic<GenericChargePointInterface::modes_t> mv_mode{GenericChargePointInterface::modes_t::prefer_ocpp_2};
    std::atomic<ocpp::OcppProtocolVersion> mv_ocpp_protocol_version{ocpp::OcppProtocolVersion::Unknown};
    std::atomic_bool mv_started{false};
    std::atomic_bool mv_shutting_down{false};

    struct ErrorEventIds {
        // id of the event an active error is raised with, by the uuid of the error
        std::map<std::string, std::int32_t> raised;
        // uuid and raise id of the errors cleared last: evse_manager/Inoperative can arrive after its cause is cleared
        std::deque<std::pair<std::string, std::int32_t>> recently_cleared;
        // id evse_manager/Inoperative named as its cause when it was raised, by its uuid
        std::map<std::string, std::int32_t> cause_of_inoperative;
    };
    everest::lib::util::monitor<ErrorEventIds> mv_error_event_ids;
    /// \returns the id of the event the first of \p causes that is or was raised was reported with
    static std::optional<std::int32_t> cause_event_id_of(const ErrorEventIds& ids,
                                                         const std::vector<Everest::error::UUID>& causes);
    everest::lib::util::monitor<std::map<std::int32_t, std::string>> mv_evse_evcc_id;
    everest::lib::util::monitor<std::map<std::int32_t, bool>> mv_evse_ready_map;
    everest::lib::util::monitor<std::map<std::int32_t, std::optional<float>>> mv_evse_soc_map;

    // Pending configure_network requests, keyed by a unique request_id (not configuration_slot, which
    // repeats across libocpp's per-slot retries). The stored slot lets a re-request drop the stale attempt.
    struct PendingNetworkConfigRequest {
        std::int32_t configuration_slot;
        std::promise<ocpp::ConfigNetworkResult> promise;
    };
    std::int32_t mv_next_network_config_request_id{1}; // guarded by the monitor lock below
    everest::lib::util::monitor<std::map<std::int32_t, PendingNetworkConfigRequest>> mv_pending_network_config_requests;

    /// \brief Fails all pending configure_network promises so a ConnectivityManager blocked on one of the
    /// futures does not have to run into its NetworkConfigTimeout during shutdown.
    void drain_pending_network_config_requests();

    // needs to be thread safe - used by v2_chargepoint and this object
    std::unique_ptr<module::TransactionHandler> m_transaction_handler;

    // protected by m_member_mux - used in device model storage and this object
    std::map<std::int32_t, types::evse_board_support::HardwareCapabilities> m_evse_hardware_capabilities_map;
    std::map<std::int32_t, std::vector<types::iso15118::EnergyTransferMode>> m_evse_supported_energy_transfer_modes;
    std::map<std::int32_t, bool> m_evse_service_renegotiation_supported;

    Everest::SteadyTimer m_charging_schedules_timer;
    Everest::SteadyTimer m_grid_support_heartbeat_timer;

    everest::lib::util::monitor<GridSupportState> m_grid_support_state;

    /// \brief evse_id -> grid_support connection serving it, from each connection's framework mapping.
    /// Written once in ready() before the charge point exists (der_active_directives_callback fires during
    /// its construction) and before any reader thread; read-only afterwards, so no lock.
    std::map<std::int32_t, grid_supportIntf*> m_grid_support_by_evse;

    std::mutex m_chargepoint_state_mutex; // mutex used for start/stop operations
    std::mutex m_session_event_mutex;
    std::mutex m_member_mux;

    EventQueue m_event_queue;
    MonitorList m_monitor_list;

    // session ids of sessions that have been resumed by the EvseManager (e.g. after power loss);
    // passed to the charge point on start() so matching transactions are not stopped (protected by m_member_mux)
    std::set<std::string> m_resuming_session_ids;

    // Serialize + coalesce the charging-schedule recompute: it fires concurrently from the interval timer,
    // the libocpp message thread, and the K28 on_deadline/reaper callbacks.
    std::mutex recompute_mutex;
    std::atomic_bool recompute_pending{false};

    struct ResetState {
        std::thread thread;
        bool running{false};
    };
    // Runs the stop and system reset of an accepted Reset off the caller's thread, which on OCPP 2.x is
    // libocpp's websocket receive thread; stopping the charge point may join that thread.
    everest::lib::util::monitor<ResetState> m_reset;
    // EVSEs whose transaction a reset stopped and that have not reported TransactionFinished yet
    everest::lib::util::monitor<std::set<std::int32_t>> m_reset_pending_stops;
    // EVSEs that were charging when a reset with resumption started and have not reported their pause yet
    everest::lib::util::monitor<std::set<std::int32_t>> m_reset_pending_pauses;
    // EVSEs that transfer energy according to their session events
    everest::lib::util::monitor<std::set<std::int32_t>> m_charging_evses;
    void track_charging_evse(std::int32_t evse_id, types::evse_manager::SessionEventEnum event);
    void join_reset_thread();

    // The remote start that was published for validation and whose response to the CSMS is not known yet.
    struct PendingRemoteStart {
        std::optional<std::string> request_id;
        bool awaits_verdict{false};
        std::optional<types::ocpp::RemoteStartValidationResponse> verdict;
    };
    everest::lib::util::monitor<PendingRemoteStart> m_pending_remote_start;

    // Queue the event if OCPP hasn't started yet; returns true when it was queued.
    bool enqueue_if_not_started(std::int32_t evse_id, const Event& event);

public:
    using ConfigServiceClient = std::shared_ptr<Everest::config::ConfigServiceClient>;

    GenericOcpp(GenericChargePointInterface& charge_point, const ModuleInfo& info, ConfigInterface& config,
                const provides_t& provides, const requires_t& requirements, DeviceModelSources& device_model_sources) :
        mv_charge_point(charge_point),
        mv_info(info),
        mv_config(config),
        mv_provides(provides),
        mv_requires(requirements),
        mv_device_model_sources(device_model_sources) {
    }

    ~GenericOcpp() override;

    void set_mode(GenericChargePointInterface::modes_t new_mode) {
        mv_mode = new_mode;
        mv_charge_point.set_mode(new_mode);
    }

    // ------------------------------------------------------------------------
    // GenericOcppInterface

    types::authorization::ValidationResult
    handle_validate_token(const types::authorization::ProvidedIdToken& provided_token) override;
    types::ocpp::DataTransferResponse handle_data_transfer(const types::ocpp::DataTransferRequest& request) override;
    bool handle_stop() override;
    bool handle_restart() override;
    void handle_security_event(const types::ocpp::SecurityEvent& event) override;
    std::vector<types::ocpp::GetVariableResult>
    handle_get_variables(const std::vector<types::ocpp::GetVariableRequest>& requests) override;
    std::vector<types::ocpp::SetVariableResult>
    handle_set_variables(const std::vector<types::ocpp::SetVariableRequest>& requests,
                         const std::string& source) override;
    types::ocpp::ChangeAvailabilityResponse
    handle_change_availability(const types::ocpp::ChangeAvailabilityRequest& request) override;
    void handle_monitor_variables(const std::vector<types::ocpp::ComponentVariable>& component_variables) override;
    std::vector<types::ocpp::GetVariableResult>
    handle_monitor_and_get_variables(const std::vector<types::ocpp::ComponentVariable>& component_variables) override;
    bool handle_remote_start_verdict(const types::ocpp::RemoteStartValidationResponse& verdict) override;

    // ------------------------------------------------------------------------
    // startup

    void init();
    void ready(const ConfigServiceClient& client);

    // Gate our own callers before GenericChargePoint::shutdown() so they avoid calling into the
    // charge point: command handlers return failure responses where applicable or become no-ops,
    // events are queued, and any in-flight schedule recompute is waited out.
    void shutdown();

    void connect_websocket() {
        mv_charge_point.connect_websocket();
    }

    void disconnect_websocket() {
        mv_charge_point.disconnect_websocket();
    }

    // ------------------------------------------------------------------------
    // public handlers/callbacks

    void cb_error_cleared_handler(const Everest::error::Error& error);
    void cb_error_handler(const Everest::error::Error& error);

    // ------------------------------------------------------------------------
    // general purpose

    [[nodiscard]] const MonitorList& get_monitor_list() const {
        return m_monitor_list;
    }

protected:
    // Keeps the transactions of all EVSEs for resumption after a reset, stops those that cannot be kept
    void prepare_resume_after_reset(const TransactionResumption& resumption, types::system::ResetType reset_type);
    // Undoes prepare_resume_after_reset() for a reset that did not take place
    void cancel_resume_after_reset();
    // Waits until the EVSEs reported their pause and the CSMS acknowledged the transaction messages, or until deadline
    void wait_for_reset_reports(std::chrono::steady_clock::time_point deadline);
    // How long a reset waits for the transactions it stopped to be reported
    std::chrono::milliseconds m_reset_stop_timeout{std::chrono::seconds(30)};
    // How often a reset checks whether the CSMS acknowledged the transaction messages
    std::chrono::milliseconds m_reset_message_poll_interval{100};

    // Access to member variables for unit tests
    [[nodiscard]] auto& evse_evcc_id() {
        return mv_evse_evcc_id;
    }
    [[nodiscard]] auto& evse_hardware_capabilities_map() {
        return m_evse_hardware_capabilities_map;
    }
    [[nodiscard]] auto& evse_soc_map() {
        return mv_evse_soc_map;
    }
    [[nodiscard]] auto& evse_supported_energy_transfer_modes() {
        return m_evse_supported_energy_transfer_modes;
    }
    [[nodiscard]] auto& grid_support_state() {
        return m_grid_support_state;
    }

    EventInfo convert_error(const Everest::error::Error& error, bool cleared);

    void init_check_energy_sink();
    void init_custom_error_mapping();
    void init_error_handlers();
    void init_evse_maps();
    void init_subscribe();
    void init_external_owners();
    void init_evse_subscribe();

    void ready_custom_error_mapping(const GenericChargePointInterface::ConnectorStructure& evse_connector_structure);
    void ready_event_queue();
    void ready_module_configuration();
    /// \brief Asks every ocpp_device_model connection for the registrations of its owners
    void ready_external_owners();
    void ready_transaction_handler();

    // Pop-and-set discipline for configure_network promises: find the pending request keyed by \p request_id
    // under the monitor lock, move the promise out and erase it while holding the lock, then release the lock
    // and only THEN call set_value. First popper wins; if the entry is already gone this is a no-op.
    void fulfill_network_request(std::int32_t request_id, const ocpp::ConfigNetworkResult& result);

    // every Event alternative needs an overload; a missing one is a compile error
    void visit_impl(std::int32_t, const std::monostate&) {
    }
    void visit_impl(std::int32_t evse_id, const types::evse_manager::SessionEvent& session_event);
    void visit_impl(std::int32_t evse_id, const EventInfo& event);
    void visit_impl(std::int32_t evse_id, const powermeter_t& meter);
    void visit_impl(std::int32_t evse_id, const types::system::FirmwareUpdateStatus& fw_update_status);
    void visit_impl(std::int32_t evse_id, const types::system::LogStatus& log_status);
    void visit_impl(std::int32_t evse_id, const types::reservation::ReservationUpdateStatus& status);

    // ------------------------------------------------------------------------
    // GenericChargePointCallbacks

    void cb_all_connectors_unavailable() override;
    void cb_boot_notification(const ocpp::v2::BootNotificationResponse& boot_notification_response) override;
    bool cb_cancel_reservation(std::int32_t reservation_id) override;
    void cb_charging_needs(std::int32_t extensions_id, const types::iso15118::ChargingNeeds& charging_needs) override;
    ocpp::v2::ClearDisplayMessageResponse
    cb_clear_display_message(const ocpp::v2::ClearDisplayMessageRequest& request) override;
    std::future<ocpp::ConfigNetworkResult> cb_configure_network_connection_profile(
        std::int32_t configuration_slot, const ocpp::v2::NetworkConnectionProfile& network_connection_profile) override;
    bool cb_connector_effective_operative_status(std::int32_t evse_id, std::int32_t connector_id,
                                                 ocpp::v2::OperationalStatusEnum new_status) override;
    void cb_connection_state_changed(const types::ocpp::ConnectionStatus& connection_status,
                                     ocpp::OcppProtocolVersion protocol_version) override;
    ocpp::v2::DataTransferResponse cb_data_transfer(const ocpp::v2::DataTransferRequest& request) override;
    void cb_default_price(const types::session_cost::DefaultPrice& messages) override;
    void cb_der_active_directives(const std::vector<ocpp::v21::SetDERControlRequest>& active_controls) override;
    void cb_enforced_limits(std::int32_t evse_id, const types::energy::EnforcedLimits& limits) override;
    void cb_ev_info(std::int32_t evse_id, const types::evse_manager::EVInfo& ev_info) override;
    void cb_fault_cleared_handler(std::int32_t evse_id, const Everest::error::Error& error) override;
    void cb_fault_handler(std::int32_t evse_id, const Everest::error::Error& error) override;
    void cb_fault_updated_handler(std::int32_t evse_id, const Everest::error::Error& error);
    void cb_firmware_update_status(types::system::FirmwareUpdateStatus status) override;
    void cb_get_15118_ev_certificate_response(std::int32_t connector_id,
                                              const ocpp::v2::Get15118EVCertificateResponse& response,
                                              ocpp::v2::CertificateActionEnum certificate_action) override;
    std::vector<ocpp::DisplayMessage>
    cb_get_display_message(const ocpp::v2::GetDisplayMessagesRequest& request) override;
    ocpp::v2::GetLogResponse cb_get_log_request(const types::system::UploadLogsRequest& request) override;
    void cb_hw_capabilities(std::int32_t evse_id,
                            const types::evse_board_support::HardwareCapabilities& hw_capabilities) override;
    ocpp::ReservationCheckStatus
    cb_is_reservation_for_token(std::int32_t evse_id, const ocpp::CiString<255>& idToken,
                                const std::optional<ocpp::CiString<255>>& groupIdToken) override;
    bool cb_is_reset_allowed(const std::optional<std::int32_t>& evse_id, ResetType type) override;
    void cb_iso15118_certificate_request(std::int32_t extensions_id,
                                         const types::iso15118::RequestExiStreamSchema& certificate_request) override;
    void cb_log_status(types::system::LogStatus status) override;
    void cb_ocpp_messages(const std::string& message, ocpp::MessageDirection direction) override;
    bool cb_pause_charging(std::int32_t evse_id) override;
    void cb_powermeter(std::int32_t evse_id, const types::powermeter::Powermeter& power_meter) override;
    void cb_powermeter_public_key_ocmf(std::int32_t evse_id, const std::string& public_key) override;
    void cb_provide_token(const IdToken& id_token) override;
    RemoteStartVerdict cb_validate_remote_start(const RemoteStartRequest& request) override;
    void cb_remote_start_response(bool accepted, const std::optional<ocpp::v2::StatusInfo>& status_info) override;
    void cb_ready(std::int32_t evse_id, bool ready) override;
    void cb_reservation_update(types::reservation::ReservationUpdateStatus status) override;
    ocpp::v2::ReserveNowStatusEnum cb_reserve_now(const ocpp::v2::ReserveNowRequest& request) override;
    void cb_reset(const std::optional<const std::int32_t>& evse_id, ResetType type,
                  const std::optional<TransactionResumption>& resumption) override;
    bool cb_resume_charging(std::int32_t evse_id) override;
    void cb_transaction_resumption_policy(const resume_policy::TransactionResumptionPolicy& policy) override;
    void cb_security_event(const ocpp::CiString<50>& event_type,
                           const std::optional<ocpp::CiString<255>>& tech_info) override;
    void cb_service_renegotiation_supported(std::int32_t extensions_id, bool service_renegotiation_supported) override;
    void cb_session_event(std::int32_t evse_id, types::evse_manager::SessionEvent session_event) override;
    void cb_set_charging_profiles() override;
    ocpp::v2::SetDisplayMessageResponse
    cb_set_display_message(const std::vector<ocpp::DisplayMessage>& messages) override;
    void cb_set_running_cost(const ocpp::RunningCost& running_cost, std::uint32_t number_of_decimals,
                             const std::optional<std::string>& currency_code) override;
    ocpp::v2::RequestStartStopStatusEnum
    cb_stop_transaction(std::int32_t evse_id, types::evse_manager::StopTransactionReason stop_reason) override;
    void cb_supported_energy_transfer_modes(
        std::int32_t evse_id,
        const std::vector<types::iso15118::EnergyTransferMode>& supported_energy_transfer_modes) override;
    void cb_tariff_message(const types::session_cost::TariffMessage& message) override;
    void cb_time_sync(const ocpp::DateTime& current_time) override;
    void cb_transaction_event(const ocpp::v2::TransactionEventRequest& transaction_event,
                              const std::optional<std::string>& transaction_id,
                              const ocpp::DateTime& timestamp) override;
    void cb_transaction_event_response(const ocpp::v2::TransactionEventRequest& transaction_event,
                                       const ocpp::v2::TransactionEventResponse& transaction_event_response,
                                       const std::optional<std::string>& transaction_id,
                                       const ocpp::DateTime& timestamp) override;
    ocpp::v2::UnlockConnectorResponse cb_unlock_connector(std::int32_t evse_id, std::int32_t connector_id) override;
    bool cb_update_allowed_energy_transfer_modes(
        const std::vector<ocpp::v2::EnergyTransferModeEnum>& allowed_energy_transfer_modes,
        const ocpp::CiString<36>& transaction_id) override;
    ocpp::v2::UpdateFirmwareResponse
    cb_update_firmware_request(const ocpp::v2::UpdateFirmwareRequest& request) override;
    ocpp::v2::SetNetworkProfileStatusEnum
    cb_validate_network_profile(const ocpp::v2::NetworkConnectionProfile& network_connection_profile) override;
    void cb_variable_set(const ocpp::v2::SetVariableData& set_variable_data) override;
    void cb_waiting_for_external_ready(std::int32_t evse_id, bool ready) override;
    std::shared_ptr<const module::custom_error_mapping::CustomFileErrorMapping> custom_error_mapping() const override;
    bool report_causes_of_inoperative() const override;
    std::chrono::milliseconds error_report_hold_time() const override;
    void transaction_add(std::int32_t evse_id,
                         const std::shared_ptr<module::TransactionData>& transaction_data) override;
    std::shared_ptr<module::TransactionData> transaction_data(std::int32_t evse_id) override;
    module::TxEventEffect transaction_event(std::int32_t evse_id, module::TxEvent tx_event) override;
    bool transaction_is_ev_connect_timeout(std::int32_t evse_id, std::chrono::seconds ev_connection_timeout) override;
    void transaction_reset(std::int32_t evse_id) override;
    void update_evcc_id_token(std::int32_t evse, ocpp::v2::IdToken& id_token) override;

    // ------------------------------------------------------------------------
    // other callbacks

    void cb_variable_monitor(const ocpp::v2::Component& component, const ocpp::v2::Variable& variable,
                             const std::string& value);

    bool charging_schedules_timer_running();
    void charging_schedules_timer_start();
    void charging_schedules_timer_stop();

    // ------------------------------------------------------------------------
    // grid_support / DER

    /// \brief True when the selected mode runs an OCPP 2.x charge point.
    bool ocpp_2_selected() const;

    /// \brief True when at least one grid_support connection is wired and the active charge point is OCPP
    /// 2.x (DER is a 2.x-only feature). In 1.6-only mode grid_support wiring is inert.
    bool grid_support_active() const;

    /// \brief Outcome of applying a DER capability for one EVSE via apply_der_capability.
    struct DerApplyResult {
        bool accepted{false};
        /// \brief Per-variable rejection details when accepted is false; empty when accepted.
        std::string rejected_details;
    };

    /// \brief Apply the DER capability config for \p evse_id from \p capability. Shared path for both the
    /// live set_capability handler and the ready() flush of pre-construction buffered capabilities.
    ///
    /// Registers the EVSE before the device-model write (so a republish emit reaches it). On rejection: if
    /// the EVSE already had an accepted capability, rolls back to it (restoring its config variables,
    /// leaving Enabled untouched); otherwise unregisters the EVSE.
    DerApplyResult apply_der_capability(std::int32_t evse_id, const types::grid_support::DERCapability& capability);

    /// \brief Persisted DERCtrlr Enabled for \p evse_id (AC then DC controller), or nullopt when neither
    /// controller has a persisted value. Read from the device model so a CSMS-written Enabled survives a
    /// reboot and a live capability re-report.
    std::optional<bool> read_persisted_der_enabled(std::int32_t evse_id);

    /// \brief Flip capabilities live and empty the pre-construction buffered DER capabilities into libocpp
    /// at ready(). Only meaningful when a grid_support consumer is connected.
    void flush_pending_grid_support();

    /// \brief Snapshot each registered EVSE's active directive set under one state handle, then push each
    /// to the grid_support consumer after releasing the handle. No-op when no consumer is connected.
    void push_active_directive_sets();

    /// \brief Populate m_grid_support_by_evse from the connections' framework mappings. An unmapped
    /// connection, or one mapping an already-served EVSE, is logged and excluded. An unwired EVSE gets no DER
    /// controller registered.
    void init_grid_support_routing();

    /// \brief Resolve the grid_support connection mapped to \p evse_id, or nullptr if none.
    grid_supportIntf* grid_support_for_evse(std::int32_t evse_id) const;

    void grid_support_heartbeat_timer_callback();
    void grid_support_heartbeat_timer_start();
    void grid_support_heartbeat_timer_stop();

    /// \brief Handle a DER capability published by the grid_support provider for one EVSE. Buffers until the
    /// charge point exists, then applies it via apply_der_capability.
    void on_grid_support_capability(const types::grid_support::EVSECapability& evse_capability);

    /// \brief Forward a grid alarm raised by the grid_support provider to the CSMS. Buffers until the charge
    /// point exists.
    void on_grid_support_alarm(const types::grid_support::GridAlarm& alarm);

    std::pair<GenericChargePointInterface::ConnectorStructure, GenericChargePointInterface::ConnectorStructureV16>
    get_connector_structure();
    void process_authorised(std::int32_t evse_id, std::int32_t connector_id,
                            const types::evse_manager::SessionEvent& session_event);
    void process_deauthorised(std::int32_t evse_id, std::int32_t connector_id,
                              const types::evse_manager::SessionEvent& session_event);
    void process_charging_paused_ev(std::int32_t evse_id, std::int32_t connector_id,
                                    const types::evse_manager::SessionEvent& session_event);
    void process_charging_paused_evse(std::int32_t evse_id, std::int32_t connector_id,
                                      const types::evse_manager::SessionEvent& session_event);
    void process_charging_started(std::int32_t evse_id, std::int32_t connector_id,
                                  const types::evse_manager::SessionEvent& session_event);
    void process_disabled(std::int32_t evse_id, std::int32_t connector_id,
                          const types::evse_manager::SessionEvent& session_event);
    void process_enabled(std::int32_t evse_id, std::int32_t connector_id,
                         const types::evse_manager::SessionEvent& session_event);
    void process_reservation_end(std::int32_t evse_id, std::int32_t connector_id);
    void process_reserved(std::int32_t evse_id, std::int32_t connector_id);
    void process_session_event(std::int32_t evse_id, const types::evse_manager::SessionEvent& session_event);
    void process_session_finished(std::int32_t evse_id, std::int32_t connector_id,
                                  const types::evse_manager::SessionEvent& session_event);
    void process_session_resumed(std::int32_t evse_id, std::int32_t connector_id,
                                 const types::evse_manager::SessionEvent& session_event);
    void process_session_started(std::int32_t evse_id, std::int32_t connector_id,
                                 const types::evse_manager::SessionEvent& session_event);
    void process_transaction_finished(std::int32_t evse_id, std::int32_t connector_id,
                                      const types::evse_manager::SessionEvent& session_event);
    void process_transaction_started(std::int32_t evse_id, std::int32_t connector_id,
                                     const types::evse_manager::SessionEvent& session_event);
    void process_tx_event_effect(std::int32_t evse_id, module::TxEventEffect tx_event_effect,
                                 const types::evse_manager::SessionEvent& session_event);
    void publish_charging_schedules(const std::vector<ocpp::v2::EnhancedCompositeSchedule>& composite_schedules);
    void set_external_limits(const std::vector<ocpp::v2::EnhancedCompositeSchedule>& composite_schedules);
    void wait_all_ready();
};

} // namespace ocpp_multi
