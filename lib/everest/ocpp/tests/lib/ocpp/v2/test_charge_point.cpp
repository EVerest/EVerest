// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "comparators.hpp"
#include "connectivity_manager_mock.hpp"
#include "device_model_test_helper.hpp"
#include "everest/logging.hpp"
#include "evse_security_mock.hpp"
#include "lib/ocpp/common/database_testing_utils.hpp"
#include "mocks/smart_charging_mock.hpp"
#include "ocpp/common/call_types.hpp"
#include "ocpp/common/message_queue.hpp"
#include "ocpp/v2/charge_point.hpp"
#include "ocpp/v2/ctrlr_component_variables.hpp"
#include "ocpp/v2/device_model_storage_sqlite.hpp"
#include "ocpp/v2/init_device_model_db.hpp"
#include "ocpp/v2/messages/BootNotification.hpp"
#include "ocpp/v2/messages/GetCertificateStatus.hpp"
#include "ocpp/v2/ocpp_enums.hpp"
#include "ocpp/v2/types.hpp"
#include "ocpp/v21/messages/NotifyDERAlarm.hpp"
#include "ocpp/v21/messages/SetDERControl.hpp"
#include "smart_charging_test_utils.hpp"
#include "test_temp_paths.hpp"

#include "gmock/gmock.h"
#include <algorithm>
#include <atomic>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <condition_variable>
#include <deque>
#include <future>
#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

static const ocpp::v2::AddChargingProfileSource DEFAULT_REQUEST_TO_ADD_PROFILE_SOURCE =
    ocpp::v2::AddChargingProfileSource::SetChargingProfile;
static const std::string TEMP_OUTPUT_PATH = libocpp_test::unique_temp_directory("ocpp201_message_log").string();
static const std::string DEFAULT_TX_ID = "10c75ff7-74f5-44f5-9d01-f649f3ac7b78";

namespace ocpp::v2 {

class ChargePointCommonTestFixtureV2 : public DatabaseTestingUtils {
public:
    ChargePointCommonTestFixtureV2() :
        device_model(create_device_model()), evse_connector_structure(create_evse_connector_structure()) {
    }
    ~ChargePointCommonTestFixtureV2() {
    }

    std::map<std::int32_t, std::int32_t> create_evse_connector_structure() {
        std::map<std::int32_t, std::int32_t> evse_connector_structure;
        evse_connector_structure.insert_or_assign(1, 1);
        evse_connector_structure.insert_or_assign(2, 1);
        return evse_connector_structure;
    }

    void create_device_model_db(const std::string& path) {
        InitDeviceModelDb db(path, MIGRATION_FILES_PATH);
        auto component_configs = get_all_component_configs(CONFIG_PATH);
        std::vector<DeviceModelVariable> variables;
        DeviceModelVariable v2x_enabled;
        v2x_enabled.name = "Enabled";
        VariableCharacteristics v2x_enabled_characteristics;
        v2x_enabled_characteristics.dataType = DataEnum::boolean;
        v2x_enabled_characteristics.supportsMonitoring = false;
        v2x_enabled.characteristics = v2x_enabled_characteristics;
        DbVariableAttribute v2x_enabled_attribute;
        v2x_enabled_attribute.variable_attribute.mutability = MutabilityEnum::ReadWrite;
        v2x_enabled_attribute.variable_attribute.value = "false";
        v2x_enabled_attribute.variable_attribute.type = AttributeEnum::Actual;
        v2x_enabled.attributes = std::vector<DbVariableAttribute>{v2x_enabled_attribute};
        variables.push_back(v2x_enabled);
        DeviceModelVariable v2x_available;
        v2x_available.name = "Available";
        VariableCharacteristics v2x_available_characteristics;
        v2x_available_characteristics.dataType = DataEnum::boolean;
        v2x_available_characteristics.supportsMonitoring = false;
        v2x_available.characteristics = v2x_available_characteristics;
        DbVariableAttribute v2x_available_attribute;
        v2x_available_attribute.variable_attribute.mutability =
            MutabilityEnum::ReadWrite; // Made readwrite to be able to modify during Tests
        v2x_available_attribute.variable_attribute.value = "false";
        v2x_available_attribute.variable_attribute.type = AttributeEnum::Actual;
        v2x_available.attributes = std::vector<DbVariableAttribute>{v2x_available_attribute};
        variables.push_back(v2x_available);
        ComponentKey v2x_ctrl;
        v2x_ctrl.name = "V2XChargingCtrlr";
        v2x_ctrl.evse_id = 1;
        component_configs.insert(std::make_pair(v2x_ctrl, variables));
        v2x_ctrl.evse_id = 2;
        component_configs.insert(std::make_pair(v2x_ctrl, variables));

        // ACDERCtrlr on an in-range EVSE: Available is a ReadOnly capability flag fixed true, Enabled is the
        // ReadWrite runtime gate defaulting false. The DER block must stay unbuilt until Enabled flips true.
        std::vector<DeviceModelVariable> ac_der_variables;
        DeviceModelVariable ac_der_available;
        ac_der_available.name = "Available";
        VariableCharacteristics ac_der_available_characteristics;
        ac_der_available_characteristics.dataType = DataEnum::boolean;
        ac_der_available_characteristics.supportsMonitoring = false;
        ac_der_available.characteristics = ac_der_available_characteristics;
        DbVariableAttribute ac_der_available_attribute;
        ac_der_available_attribute.variable_attribute.mutability = MutabilityEnum::ReadOnly;
        ac_der_available_attribute.variable_attribute.value = "true";
        ac_der_available_attribute.variable_attribute.type = AttributeEnum::Actual;
        ac_der_available.attributes = std::vector<DbVariableAttribute>{ac_der_available_attribute};
        ac_der_variables.push_back(ac_der_available);
        DeviceModelVariable ac_der_enabled;
        ac_der_enabled.name = "Enabled";
        VariableCharacteristics ac_der_enabled_characteristics;
        ac_der_enabled_characteristics.dataType = DataEnum::boolean;
        ac_der_enabled_characteristics.supportsMonitoring = false;
        ac_der_enabled.characteristics = ac_der_enabled_characteristics;
        DbVariableAttribute ac_der_enabled_attribute;
        ac_der_enabled_attribute.variable_attribute.mutability = MutabilityEnum::ReadWrite;
        ac_der_enabled_attribute.variable_attribute.value = "false";
        ac_der_enabled_attribute.variable_attribute.type = AttributeEnum::Actual;
        ac_der_enabled.attributes = std::vector<DbVariableAttribute>{ac_der_enabled_attribute};
        ac_der_variables.push_back(ac_der_enabled);
        ComponentKey ac_der_ctrl;
        ac_der_ctrl.name = "ACDERCtrlr";
        ac_der_ctrl.evse_id = 2;
        component_configs.insert(std::make_pair(ac_der_ctrl, ac_der_variables));

        db.initialize_database(component_configs, true);
    }

    std::shared_ptr<DeviceModel>
    create_device_model(const std::optional<std::string> ac_phase_switching_supported = "true") {
        create_device_model_db(DEVICE_MODEL_DB_IN_MEMORY_PATH);
        auto device_model_storage = std::make_unique<DeviceModelStorageSqlite>(DEVICE_MODEL_DB_IN_MEMORY_PATH);
        auto device_model = std::make_shared<DeviceModel>(std::move(device_model_storage));
        // Defaults
        const auto& charging_rate_unit_cv = ControllerComponentVariables::ChargingScheduleChargingRateUnit;
        device_model->set_value(charging_rate_unit_cv.component, charging_rate_unit_cv.variable.value(),
                                AttributeEnum::Actual, "A,W", "test", true);

        const auto& ac_phase_switching_cv = ControllerComponentVariables::ACPhaseSwitchingSupported;
        device_model->set_value(ac_phase_switching_cv.component, ac_phase_switching_cv.variable.value(),
                                AttributeEnum::Actual, ac_phase_switching_supported.value_or(""), "test", true);

        return device_model;
    }

    std::vector<ChargingSchedulePeriod>
    create_charging_schedule_periods(const std::vector<std::int32_t>& start_periods) {
        auto charging_schedule_periods = std::vector<ChargingSchedulePeriod>();
        for (auto start_period : start_periods) {
            ChargingSchedulePeriod charging_schedule_period;
            charging_schedule_period.startPeriod = start_period;
            charging_schedule_periods.push_back(charging_schedule_period);
        }

        return charging_schedule_periods;
    }

    std::shared_ptr<DatabaseHandler> create_database_handler() {
        auto database_connection =
            std::make_unique<everest::db::sqlite::Connection>(libocpp_test::unique_temp_path("ocpp201_cp", ".db"));
        return std::make_shared<DatabaseHandler>(std::move(database_connection), MIGRATION_FILES_LOCATION_V2);
    }

    std::shared_ptr<MessageQueue<v2::MessageType>>
    create_message_queue(std::shared_ptr<DatabaseHandler>& database_handler) {
        const auto DEFAULT_MESSAGE_QUEUE_SIZE_THRESHOLD = 2E5;
        return std::make_shared<ocpp::MessageQueue<v2::MessageType>>(
            [this](json message) -> bool {
                this->sent_messages.push_back(message);
                return false;
            },
            MessageQueueConfig<v2::MessageType>{
                this->device_model->get_value<int>(ControllerComponentVariables::MessageAttempts),
                this->device_model->get_value<int>(ControllerComponentVariables::MessageAttemptInterval),
                this->device_model->get_optional_value<int>(ControllerComponentVariables::MessageQueueSizeThreshold)
                    .value_or(DEFAULT_MESSAGE_QUEUE_SIZE_THRESHOLD),
                this->device_model->get_optional_value<bool>(ControllerComponentVariables::QueueAllMessages)
                    .value_or(false),
                {},
                this->device_model->get_value<int>(ControllerComponentVariables::MessageTimeout)},
            database_handler);
    }

    void configure_callbacks_with_mocks() {
        callbacks.is_reset_allowed_callback = is_reset_allowed_callback_mock.AsStdFunction();
        callbacks.reset_callback = reset_callback_mock.AsStdFunction();
        callbacks.stop_transaction_callback = stop_transaction_callback_mock.AsStdFunction();
        callbacks.pause_charging_callback = pause_charging_callback_mock.AsStdFunction();
        callbacks.connector_effective_operative_status_changed_callback =
            connector_effective_operative_status_changed_callback_mock.AsStdFunction();
        callbacks.get_log_request_callback = get_log_request_callback_mock.AsStdFunction();
        callbacks.unlock_connector_callback = unlock_connector_callback_mock.AsStdFunction();
        callbacks.remote_start_transaction_callback = remote_start_transaction_callback_mock.AsStdFunction();
        callbacks.is_reservation_for_token_callback = is_reservation_for_token_callback_mock.AsStdFunction();
        callbacks.update_firmware_request_callback = update_firmware_request_callback_mock.AsStdFunction();
        callbacks.security_event_callback = security_event_callback_mock.AsStdFunction();
        callbacks.set_charging_profiles_callback = set_charging_profiles_callback_mock.AsStdFunction();
        callbacks.reserve_now_callback = reserve_now_callback_mock.AsStdFunction();
        callbacks.cancel_reservation_callback = cancel_reservation_callback_mock.AsStdFunction();
        callbacks.update_allowed_energy_transfer_modes_callback =
            update_allowed_energy_transfer_modes_callback.AsStdFunction();
        callbacks.der_active_directives_callback = [this](const std::vector<ocpp::v21::SetDERControlRequest>& active) {
            this->der_active_directives_emit_count++;
            this->last_der_active_directives = active;
        };
    }

    std::shared_ptr<DeviceModel> device_model;
    std::map<std::int32_t, std::int32_t> evse_connector_structure;

    std::vector<json> sent_messages;

    testing::MockFunction<bool(const std::optional<const std::int32_t> evse_id, const ResetEnum& reset_type)>
        is_reset_allowed_callback_mock;
    testing::MockFunction<void(const std::optional<const std::int32_t> evse_id, const ResetEnum& reset_type)>
        reset_callback_mock;
    testing::MockFunction<RequestStartStopStatusEnum(const std::int32_t evse_id, const ReasonEnum& stop_reason)>
        stop_transaction_callback_mock;
    testing::MockFunction<void(const std::int32_t evse_id)> pause_charging_callback_mock;
    testing::MockFunction<void(const std::int32_t evse_id, const std::int32_t connector_id,
                               const OperationalStatusEnum new_status)>
        connector_effective_operative_status_changed_callback_mock;
    testing::MockFunction<GetLogResponse(const GetLogRequest& request)> get_log_request_callback_mock;
    testing::MockFunction<UnlockConnectorResponse(const std::int32_t evse_id, const std::int32_t connecor_id)>
        unlock_connector_callback_mock;
    testing::MockFunction<void(const RequestStartTransactionRequest& request, const bool authorize_remote_start,
                               const RequestStartTransactionResponse& response)>
        remote_start_transaction_callback_mock;
    testing::MockFunction<ocpp::ReservationCheckStatus(const std::int32_t evse_id, const CiString<255> idToken,
                                                       const std::optional<CiString<255>> groupIdToken)>
        is_reservation_for_token_callback_mock;
    testing::MockFunction<UpdateFirmwareResponse(const UpdateFirmwareRequest& request)>
        update_firmware_request_callback_mock;
    testing::MockFunction<void(const CiString<50>& event_type, const std::optional<CiString<255>>& tech_info)>
        security_event_callback_mock;
    testing::MockFunction<void()> set_charging_profiles_callback_mock;
    testing::MockFunction<ReserveNowStatusEnum(const ReserveNowRequest& request)> reserve_now_callback_mock;
    testing::MockFunction<bool(const std::int32_t reservationId)> cancel_reservation_callback_mock;
    testing::MockFunction<
        std::optional<bool(const std::vector<ocpp::v2::EnergyTransferModeEnum> allowed_energy_transfer_modes,
                           const CiString<36> transaction_id)>>
        update_allowed_energy_transfer_modes_callback;

    ocpp::v2::Callbacks callbacks;

    int der_active_directives_emit_count = 0;
    std::vector<ocpp::v21::SetDERControlRequest> last_der_active_directives;
};

/*
 * K01.FR.02 states
 *
 *     "The CSMS MAY send a new charging profile for the EVSE that SHALL be used
 *      as a limit schedule for the EV."
 *
 * When using libocpp, a charging station is notified of a new charging profile
 * by means of the set_charging_profiles_callback. In order to ensure that a new
 * profile can be immediately "used as a limit schedule for the EV", a
 * valid set_charging_profiles_callback must be provided.
 *
 * As part of testing that K01.FR.02 is met, we provide the following tests that
 * confirm an OCPP 2.0.1 ChargePoint with smart charging enabled will only
 * consider its collection of callbacks valid if set_charging_profiles_callback
 * is provided.
 */

TEST_F(ChargePointCommonTestFixtureV2, K01FR02_CallbacksValidityChecksIfSetChargingProfilesCallbackExists) {
    configure_callbacks_with_mocks();
    callbacks.set_charging_profiles_callback = nullptr;

    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

/*
 * For completeness, we also test that all other callbacks are checked by
 * all_callbacks_valid.
 */

TEST_F(ChargePointCommonTestFixtureV2, K01FR02_CallbacksAreInvalidWhenNotProvided) {
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2, K01FR02_CallbacksAreValidWhenAllRequiredCallbacksProvided) {
    configure_callbacks_with_mocks();
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2, K01FR02_CallbacksValidityChecksIfResetIsAllowedCallbackExists) {
    configure_callbacks_with_mocks();
    callbacks.is_reset_allowed_callback = nullptr;

    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2, K01FR02_CallbacksValidityChecksIfResetCallbackExists) {
    configure_callbacks_with_mocks();
    callbacks.reset_callback = nullptr;

    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2, K01FR02_CallbacksValidityChecksIfStopTransactionCallbackExists) {
    configure_callbacks_with_mocks();
    callbacks.stop_transaction_callback = nullptr;

    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2, K01FR02_CallbacksValidityChecksIfPauseChargingCallbackExists) {
    configure_callbacks_with_mocks();
    callbacks.pause_charging_callback = nullptr;

    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2,
       K01FR02_CallbacksValidityChecksIfConnectorEffectiveOperativeStatusChangedCallbackExists) {
    configure_callbacks_with_mocks();
    callbacks.connector_effective_operative_status_changed_callback = nullptr;

    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2, K01FR02_CallbacksValidityChecksIfGetLogRequestCallbackExists) {
    configure_callbacks_with_mocks();
    callbacks.get_log_request_callback = nullptr;

    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2, K01FR02_CallbacksValidityChecksIfUnlockConnectorCallbackExists) {
    configure_callbacks_with_mocks();
    callbacks.unlock_connector_callback = nullptr;

    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2,
       K01FR02_CallbacksValidityChecksIfOptionalValidateRemoteStartCallbackIsNotSetOrNotNull) {
    configure_callbacks_with_mocks();

    callbacks.validate_remote_start_callback = nullptr;
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));

    testing::MockFunction<RemoteStartValidationResult(const RequestStartTransactionRequest& request)> callback_mock;
    callbacks.validate_remote_start_callback = callback_mock.AsStdFunction();
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2, K01FR02_CallbacksValidityChecksIfRemoteStartTransactionCallbackExists) {
    configure_callbacks_with_mocks();
    callbacks.remote_start_transaction_callback = nullptr;

    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2, K01FR02_CallbacksValidityChecksIfIsReservationForTokenCallbackExists) {
    configure_callbacks_with_mocks();
    callbacks.is_reservation_for_token_callback = nullptr;

    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2, K01FR02_CallbacksValidityChecksIfUpdateFirmwareRequestCallbackExists) {
    configure_callbacks_with_mocks();
    callbacks.update_firmware_request_callback = nullptr;

    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2, K01FR02_CallbacksValidityChecksIfSecurityEventCallbackExists) {
    configure_callbacks_with_mocks();
    callbacks.security_event_callback = nullptr;

    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2,
       K01FR02_CallbacksValidityChecksIfOptionalVariableChangedCallbackIsNotSetOrNotNull) {
    configure_callbacks_with_mocks();

    callbacks.variable_changed_callback = nullptr;
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));

    testing::MockFunction<void(const SetVariableData& set_variable_data)> variable_changed_callback_mock;
    callbacks.variable_changed_callback = variable_changed_callback_mock.AsStdFunction();
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2,
       K01FR02_CallbacksValidityChecksIfOptionalVariableNetworkProfileCallbackIsNotSetOrNotNull) {
    configure_callbacks_with_mocks();

    callbacks.validate_network_profile_callback = nullptr;
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));

    testing::MockFunction<SetNetworkProfileStatusEnum(const std::int32_t configuration_slot,
                                                      const NetworkConnectionProfile& network_connection_profile)>
        validate_network_profile_callback_mock;
    callbacks.validate_network_profile_callback = validate_network_profile_callback_mock.AsStdFunction();
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2,
       K01FR02_CallbacksValidityChecksIfOptionalConfigureNetworkConnectionProfileCallbackIsNotSetOrNotNull) {
    configure_callbacks_with_mocks();

    callbacks.configure_network_connection_profile_callback = nullptr;
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));

    testing::MockFunction<ConfigureNetworkConnectionProfileCallback> configure_network_connection_profile_callback_mock;
    callbacks.configure_network_connection_profile_callback =
        configure_network_connection_profile_callback_mock.AsStdFunction();
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2, K01FR02_CallbacksValidityChecksIfOptionalTimeSyncCallbackIsNotSetOrNotNull) {
    configure_callbacks_with_mocks();

    callbacks.time_sync_callback = nullptr;
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));

    testing::MockFunction<void(const ocpp::DateTime& currentTime)> time_sync_callback_mock;
    callbacks.time_sync_callback = time_sync_callback_mock.AsStdFunction();
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2,
       K01FR02_CallbacksValidityChecksIfOptionalBootNotificationCallbackIsNotSetOrNotNull) {
    configure_callbacks_with_mocks();

    callbacks.boot_notification_callback = nullptr;
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));

    testing::MockFunction<void(const ocpp::v2::BootNotificationResponse& response)> boot_notification_callback_mock;
    callbacks.boot_notification_callback = boot_notification_callback_mock.AsStdFunction();
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2, K01FR02_CallbacksValidityChecksIfOptionalOCPPMessagesCallbackIsNotSetOrNotNull) {
    configure_callbacks_with_mocks();

    callbacks.ocpp_messages_callback = nullptr;
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));

    testing::MockFunction<void(const std::string& message, MessageDirection direction)> ocpp_messages_callback_mock;
    callbacks.ocpp_messages_callback = ocpp_messages_callback_mock.AsStdFunction();
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2,
       K01FR02_CallbacksValidityChecksIfOptionalCSEffectiveOperativeStatusChangedCallbackIsNotSetOrNotNull) {
    configure_callbacks_with_mocks();

    callbacks.cs_effective_operative_status_changed_callback = nullptr;
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));

    testing::MockFunction<void(const OperationalStatusEnum new_status)>
        cs_effective_operative_status_changed_callback_mock;
    callbacks.cs_effective_operative_status_changed_callback =
        cs_effective_operative_status_changed_callback_mock.AsStdFunction();
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2,
       K01FR02_CallbacksValidityChecksIfOptionalEvseEffectiveOperativeStatusChangedCallbackIsNotSetOrNotNull) {
    configure_callbacks_with_mocks();

    callbacks.evse_effective_operative_status_changed_callback = nullptr;
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));

    testing::MockFunction<void(const std::int32_t evse_id, const OperationalStatusEnum new_status)>
        evse_effective_operative_status_changed_callback_mock;
    callbacks.evse_effective_operative_status_changed_callback =
        evse_effective_operative_status_changed_callback_mock.AsStdFunction();
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2,
       K01FR02_CallbacksValidityChecksIfOptionalGetCustomerInformationCallbackIsNotSetOrNotNull) {
    configure_callbacks_with_mocks();

    callbacks.get_customer_information_callback = nullptr;
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));

    testing::MockFunction<std::string(const std::optional<CertificateHashDataType> customer_certificate,
                                      const std::optional<IdToken> id_token,
                                      const std::optional<CiString<64>> customer_identifier)>
        get_customer_information_callback_mock;
    callbacks.get_customer_information_callback = get_customer_information_callback_mock.AsStdFunction();
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2,
       K01FR02_CallbacksValidityChecksIfOptionalClearCustomerInformationCallbackIsNotSetOrNotNull) {
    configure_callbacks_with_mocks();

    callbacks.clear_customer_information_callback = nullptr;
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));

    testing::MockFunction<std::string(const std::optional<CertificateHashDataType> customer_certificate,
                                      const std::optional<IdToken> id_token,
                                      const std::optional<CiString<64>> customer_identifier)>
        clear_customer_information_callback_mock;
    callbacks.clear_customer_information_callback = clear_customer_information_callback_mock.AsStdFunction();
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2,
       K01FR02_CallbacksValidityChecksIfOptionalAllConnectorsUnavailableCallbackIsNotSetOrNotNull) {
    configure_callbacks_with_mocks();

    callbacks.all_connectors_unavailable_callback = nullptr;
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));

    testing::MockFunction<void()> all_connectors_unavailable_callback_mock;
    callbacks.all_connectors_unavailable_callback = all_connectors_unavailable_callback_mock.AsStdFunction();
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2, K01FR02_CallbacksValidityChecksIfOptionalDataTransferCallbackIsNotSetOrNotNull) {
    configure_callbacks_with_mocks();

    callbacks.data_transfer_callback = nullptr;
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));

    testing::MockFunction<DataTransferResponse(const DataTransferRequest& request)> data_transfer_callback_mock;
    callbacks.data_transfer_callback = data_transfer_callback_mock.AsStdFunction();
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2,
       K01FR02_CallbacksValidityChecksIfOptionalTransactionEventCallbackIsNotSetOrNotNull) {
    configure_callbacks_with_mocks();

    callbacks.transaction_event_callback = nullptr;
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));

    testing::MockFunction<void(const TransactionEventRequest& transaction_event)> transaction_event_callback_mock;
    callbacks.transaction_event_callback = transaction_event_callback_mock.AsStdFunction();
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2,
       K01FR02_CallbacksValidityChecksIfOptionalTransactionEventResponseCallbackIsNotSetOrNotNull) {
    configure_callbacks_with_mocks();

    callbacks.transaction_event_response_callback = nullptr;
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));

    testing::MockFunction<void(const TransactionEventRequest& transaction_event,
                               const TransactionEventResponse& transaction_event_response)>
        transaction_event_response_callback_mock;
    callbacks.transaction_event_response_callback = transaction_event_response_callback_mock.AsStdFunction();
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

// A set-but-empty der_active_directives_callback is invalid (a registered-yet-null
// optional callback must fail validation); unset or non-null is valid.
TEST_F(ChargePointCommonTestFixtureV2,
       K01FR02_CallbacksValidityChecksIfOptionalDERActiveDirectivesCallbackIsNotSetOrNotNull) {
    configure_callbacks_with_mocks();

    callbacks.der_active_directives_callback = nullptr;
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));

    testing::MockFunction<void(const std::vector<ocpp::v21::SetDERControlRequest>& active_controls)>
        der_active_directives_callback_mock;
    callbacks.der_active_directives_callback = der_active_directives_callback_mock.AsStdFunction();
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

// der_active_directives_callback is required on component presence, not availability. EVSE 1 has a DC DER
// component, EVSE 2 has none, EVSE 3 has only an AC DER component (covers the AC term of der_present).
TEST_F(ChargePointCommonTestFixtureV2, DERComponentPresentRequiresActiveDirectivesCallback) {
    configure_callbacks_with_mocks();

    // EVSE 1 (DC DER present): unset callback invalid, set callback valid.
    std::map<std::int32_t, std::int32_t> evse_connector_structure_dc_der;
    evse_connector_structure_dc_der.insert_or_assign(1, 1);
    callbacks.der_active_directives_callback = std::nullopt;
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure_dc_der));

    callbacks.der_active_directives_callback = [](const std::vector<ocpp::v21::SetDERControlRequest>&) {};
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure_dc_der));

    // EVSE 4 (no DER component): absent callback is valid.
    std::map<std::int32_t, std::int32_t> evse_connector_structure_no_der;
    evse_connector_structure_no_der.insert_or_assign(4, 1);
    callbacks.der_active_directives_callback = std::nullopt;
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure_no_der));

    // EVSE 2 (AC DER only): same presence requirement via the AC term of der_present. Presence gates on the
    // Available variable existing, so Enabled==false does not hide it.
    std::map<std::int32_t, std::int32_t> evse_connector_structure_ac_der;
    evse_connector_structure_ac_der.insert_or_assign(2, 1);
    callbacks.der_active_directives_callback = std::nullopt;
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure_ac_der));

    callbacks.der_active_directives_callback = [](const std::vector<ocpp::v21::SetDERControlRequest>&) {};
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure_ac_der));
}

TEST_F(ChargePointCommonTestFixtureV2, ReservationAvailableReserveNowCallbackNotSet) {
    configure_callbacks_with_mocks();
    device_model->set_value(ControllerComponentVariables::ReservationCtrlrAvailable.component,
                            ControllerComponentVariables::ReservationCtrlrAvailable.variable.value(),
                            AttributeEnum::Actual, "true", "test", true);
    callbacks.reserve_now_callback = nullptr;
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2, ReservationAvailableCancelReservationCallbackNotSet) {
    configure_callbacks_with_mocks();
    device_model->set_value(ControllerComponentVariables::ReservationCtrlrAvailable.component,
                            ControllerComponentVariables::ReservationCtrlrAvailable.variable.value(),
                            AttributeEnum::Actual, "true", "test", true);
    callbacks.cancel_reservation_callback = nullptr;
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2, ReservationNotAvailableReserveNowCallbackNotSet) {
    configure_callbacks_with_mocks();
    device_model->set_value(ControllerComponentVariables::ReservationCtrlrAvailable.component,
                            ControllerComponentVariables::ReservationCtrlrAvailable.variable.value(),
                            AttributeEnum::Actual, "false", "test", true);
    callbacks.reserve_now_callback = nullptr;
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2, ReservationNotAvailableCancelReservationCallbackNotSet) {
    configure_callbacks_with_mocks();
    device_model->set_value(ControllerComponentVariables::ReservationCtrlrAvailable.component,
                            ControllerComponentVariables::ReservationCtrlrAvailable.variable.value(),
                            AttributeEnum::Actual, "false", "test", true);
    callbacks.cancel_reservation_callback = nullptr;
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2, NoV2XUpdateAllowedEnergyTransferModesCallbackNotSet) {
    configure_callbacks_with_mocks();
    callbacks.update_allowed_energy_transfer_modes_callback = nullptr;
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2, WithV2XUpdateAllowedEnergyTransferModesCallbackNotSet) {
    configure_callbacks_with_mocks();
    device_model->set_value(
        V2xComponentVariables::get_component_variable(1, V2xComponentVariables::Available).component,
        V2xComponentVariables::get_component_variable(1, V2xComponentVariables::Available).variable.value(),
        AttributeEnum::Actual, "true", "");
    device_model->set_value(ControllerComponents::ISO15118Ctrlr,
                            ControllerComponentVariables::ISO15118CtrlrAvailable.variable.value(),
                            AttributeEnum::Actual, "true", "");
    callbacks.update_allowed_energy_transfer_modes_callback = nullptr;
    EXPECT_FALSE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

TEST_F(ChargePointCommonTestFixtureV2, WithV2XUpdateAllowedEnergyTransferModesCallbackSet) {
    configure_callbacks_with_mocks();
    device_model->set_value(
        V2xComponentVariables::get_component_variable(1, V2xComponentVariables::Available).component,
        V2xComponentVariables::get_component_variable(1, V2xComponentVariables::Available).variable.value(),
        AttributeEnum::Actual, "true", "");
    device_model->set_value(ControllerComponents::ISO15118Ctrlr,
                            ControllerComponentVariables::ISO15118CtrlrAvailable.variable.value(),
                            AttributeEnum::Actual, "true", "");
    EXPECT_TRUE(callbacks.all_callbacks_valid(device_model, evse_connector_structure));
}

class ChargePointConstructorTestFixtureV2 : public ChargePointCommonTestFixtureV2 {
public:
    ChargePointConstructorTestFixtureV2() :
        evse_connector_structure(create_evse_connector_structure()),
        database_handler(create_database_handler()),
        evse_security(std::make_shared<EvseSecurityMock>()) {
    }
    ~ChargePointConstructorTestFixtureV2() {
    }

    std::map<std::int32_t, std::int32_t> evse_connector_structure;
    std::shared_ptr<DatabaseHandler> database_handler;
    std::shared_ptr<EvseSecurityMock> evse_security;
};

TEST_F(ChargePointCommonTestFixtureV2, OnWebsocketConnectedMirrorsMessageTimeoutBeforeRegistration) {
    auto database_handler = create_database_handler();
    configure_callbacks_with_mocks();
    auto charge_point = std::make_unique<ChargePoint>(evse_connector_structure, device_model, database_handler,
                                                      create_message_queue(database_handler), TEMP_OUTPUT_PATH,
                                                      std::make_shared<EvseSecurityMock>(), callbacks);
    const auto& cv = ControllerComponentVariables::MessageTimeout;
    ASSERT_EQ(
        device_model->set_read_only_value(cv.component, cv.variable.value(), AttributeEnum::Actual, "999", "test"),
        SetVariableStatusEnum::Accepted);
    NetworkConnectionProfile profile;
    profile.messageTimeout = 75;

    charge_point->on_websocket_connected(1, profile, OcppProtocolVersion::v201);

    EXPECT_EQ(device_model->get_value<int>(cv), 75);
}

TEST_F(ChargePointConstructorTestFixtureV2, CreateChargePoint) {
    configure_callbacks_with_mocks();

    EXPECT_NO_THROW(ocpp::v2::ChargePoint(evse_connector_structure, device_model, database_handler,
                                          create_message_queue(database_handler), "/tmp", evse_security, callbacks));
}

TEST_F(ChargePointConstructorTestFixtureV2, CreateChargePoint_LogMessagesFalse_DoesNotLogMessages) {
    configure_callbacks_with_mocks();
    const auto log_path = libocpp_test::unique_temp_directory("ocpp201_log_messages_false");
    const auto log_messages = ControllerComponentVariables::LogMessages;
    const auto log_formats = ControllerComponentVariables::LogMessagesFormat;
    device_model->set_value(log_messages.component, log_messages.variable.value(), AttributeEnum::Actual, "false",
                            "TEST", true);
    device_model->set_value(log_formats.component, log_formats.variable.value(), AttributeEnum::Actual, "log", "TEST",
                            true);

    {
        ocpp::v2::ChargePoint charge_point(evse_connector_structure, device_model, database_handler,
                                           create_message_queue(database_handler), log_path.string(), evse_security,
                                           callbacks);
    }

    EXPECT_TRUE(std::filesystem::is_empty(log_path));
    std::filesystem::remove_all(log_path);
}

TEST_F(ChargePointConstructorTestFixtureV2, CreateChargePoint_LogMessagesTrue_LogsMessages) {
    configure_callbacks_with_mocks();
    const auto log_path = libocpp_test::unique_temp_directory("ocpp201_log_messages_true");
    const auto log_messages = ControllerComponentVariables::LogMessages;
    const auto log_formats = ControllerComponentVariables::LogMessagesFormat;
    device_model->set_value(log_messages.component, log_messages.variable.value(), AttributeEnum::Actual, "true",
                            "TEST", true);
    device_model->set_value(log_formats.component, log_formats.variable.value(), AttributeEnum::Actual, "log", "TEST",
                            true);

    {
        ocpp::v2::ChargePoint charge_point(evse_connector_structure, device_model, database_handler,
                                           create_message_queue(database_handler), log_path.string(), evse_security,
                                           callbacks);
    }

    EXPECT_FALSE(std::filesystem::is_empty(log_path));
    std::filesystem::remove_all(log_path);
}

TEST_F(ChargePointConstructorTestFixtureV2, CreateChargePoint_InitializeInCorrectOrder) {
    database_handler->open_connection();
    configure_callbacks_with_mocks();
    auto message_queue = create_message_queue(database_handler);

    const auto cv = ControllerComponentVariables::ResumeTransactionsOnBoot;
    this->device_model->set_value(cv.component, cv.variable.value(), AttributeEnum::Actual, "false", "TEST", true);

    auto profile = create_charging_profile(DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
                                           create_charge_schedule(ChargingRateUnitEnum::A,
                                                                  create_charging_schedule_periods({0, 1, 2}),
                                                                  ocpp::DateTime("2024-01-17T17:00:00")),
                                           DEFAULT_TX_ID);
    database_handler->insert_or_update_charging_profile(DEFAULT_EVSE_ID, profile);

    ocpp::v2::ChargePoint charge_point(evse_connector_structure, device_model, database_handler, message_queue, "/tmp",
                                       evse_security, callbacks);

    EXPECT_NO_FATAL_FAILURE(charge_point.start(BootReasonEnum::PowerUp));

    charge_point.stop();
}

TEST_F(ChargePointConstructorTestFixtureV2,
       CreateChargePoint_EVSEConnectorStructureDefinedBadly_ThrowsDeviceModelError) {
    configure_callbacks_with_mocks();
    auto evse_connector_structure = std::map<std::int32_t, std::int32_t>();

    EXPECT_THROW(ocpp::v2::ChargePoint(evse_connector_structure, device_model, database_handler,
                                       create_message_queue(database_handler), "/tmp", evse_security, callbacks),
                 DeviceModelError);
}

TEST_F(ChargePointConstructorTestFixtureV2, CreateChargePoint_MissingDeviceModel_ThrowsInvalidArgument) {
    configure_callbacks_with_mocks();
    auto message_queue = std::make_shared<ocpp::MessageQueue<v2::MessageType>>(
        [this](json message) -> bool { return false; }, MessageQueueConfig<v2::MessageType>{}, database_handler);

    EXPECT_THROW(ocpp::v2::ChargePoint(evse_connector_structure, nullptr, database_handler, message_queue, "/tmp",
                                       evse_security, callbacks),
                 std::invalid_argument);
}

TEST_F(ChargePointConstructorTestFixtureV2, CreateChargePoint_MissingDatabaseHandler_ThrowsInvalidArgument) {
    configure_callbacks_with_mocks();
    auto message_queue = std::make_shared<ocpp::MessageQueue<v2::MessageType>>(
        [this](json message) -> bool { return false; }, MessageQueueConfig<v2::MessageType>{}, nullptr);

    auto database_handler = nullptr;

    EXPECT_THROW(ocpp::v2::ChargePoint(evse_connector_structure, device_model, database_handler, message_queue, "/tmp",
                                       evse_security, callbacks),
                 std::invalid_argument);
}

TEST_F(ChargePointConstructorTestFixtureV2, CreateChargePoint_CallbacksNotValid_ThrowsInvalidArgument) {
    EXPECT_THROW(ocpp::v2::ChargePoint(evse_connector_structure, device_model, database_handler,
                                       create_message_queue(database_handler), "/tmp", evse_security, callbacks),
                 std::invalid_argument);
}

class TestChargePoint : public ChargePoint {
public:
    using ChargePoint::get_certificate_status_from_csms;
    using ChargePoint::handle_message;
    using ChargePoint::message_callback;

    TestChargePoint(const std::map<std::int32_t, std::int32_t>& evse_connector_structure,
                    std::shared_ptr<DeviceModel> device_model, std::shared_ptr<DatabaseHandler> database_handler,
                    std::shared_ptr<MessageQueue<v2::MessageType>> message_queue, const std::string& message_log_path,
                    const std::shared_ptr<EvseSecurity> evse_security, const Callbacks& callbacks) :
        ChargePoint(evse_connector_structure, device_model, database_handler, message_queue, message_log_path,
                    evse_security, callbacks) {
    }
};

TEST_F(ChargePointCommonTestFixtureV2, FirmwareNotificationGuardTracksCycleBoundaries) {
    configure_callbacks_with_mocks();
    testing::MockFunction<void()> all_connectors_unavailable;
    callbacks.all_connectors_unavailable_callback = all_connectors_unavailable.AsStdFunction();
    auto database_handler = create_database_handler();
    TestChargePoint charge_point(create_evse_connector_structure(), device_model, database_handler,
                                 create_message_queue(database_handler), TEMP_OUTPUT_PATH,
                                 std::make_shared<EvseSecurityMock>(), callbacks);
    charge_point.start();

    EXPECT_CALL(all_connectors_unavailable, Call()).Times(1);
    charge_point.on_firmware_update_status_notification(1, FirmwareStatusEnum::InstallScheduled, true);
    charge_point.on_firmware_update_status_notification(1, FirmwareStatusEnum::InstallScheduled, true);
    testing::Mock::VerifyAndClearExpectations(&all_connectors_unavailable);

    charge_point.on_firmware_update_status_notification(1, FirmwareStatusEnum::Idle);
    EXPECT_CALL(all_connectors_unavailable, Call()).Times(1);
    charge_point.on_firmware_update_status_notification(1, FirmwareStatusEnum::InstallScheduled, true);
    testing::Mock::VerifyAndClearExpectations(&all_connectors_unavailable);

    charge_point.on_firmware_update_status_notification(1, FirmwareStatusEnum::Installed);
    EXPECT_CALL(all_connectors_unavailable, Call()).Times(1);
    charge_point.on_firmware_update_status_notification(2, FirmwareStatusEnum::InstallScheduled, true);
    charge_point.stop();
}

TEST_F(ChargePointCommonTestFixtureV2, RejectedDeferredRequestRearmsInstallNotification) {
    configure_callbacks_with_mocks();
    testing::MockFunction<void()> all_connectors_unavailable;
    callbacks.all_connectors_unavailable_callback = all_connectors_unavailable.AsStdFunction();
    const auto& defer_cv = ControllerComponentVariables::DeferFirmwareDownloadDuringTransaction;
    ASSERT_EQ(device_model->set_value(defer_cv.component, defer_cv.variable.value(), AttributeEnum::Actual, "true",
                                      "TEST", true),
              SetVariableStatusEnum::Accepted);
    auto database_handler = create_database_handler();
    TestChargePoint charge_point(create_evse_connector_structure(), device_model, database_handler,
                                 create_message_queue(database_handler), TEMP_OUTPUT_PATH,
                                 std::make_shared<EvseSecurityMock>(), callbacks);
    charge_point.start();

    EXPECT_CALL(all_connectors_unavailable, Call()).Times(1);
    charge_point.on_firmware_update_status_notification(1, FirmwareStatusEnum::InstallScheduled, true);
    testing::Mock::VerifyAndClearExpectations(&all_connectors_unavailable);

    const ocpp::DateTime timestamp("2024-01-17T17:00:00");
    charge_point.on_transaction_started(1, 1, "some-session-id", timestamp, TriggerReasonEnum::Authorized, MeterValue(),
                                        {}, {}, {}, {}, ChargingStateEnum::EVConnected);

    UpdateFirmwareRequest request;
    request.requestId = 2;
    request.firmware.location = "https://firmware.example.com/firmware.bin";
    request.firmware.retrieveDateTime = ocpp::DateTime("2024-01-01T00:00:00Z");
    ocpp::EnhancedMessage<MessageType> update_firmware;
    update_firmware.messageType = MessageType::UpdateFirmware;
    update_firmware.message = ocpp::Call<UpdateFirmwareRequest>(request);
    EXPECT_CALL(update_firmware_request_callback_mock, Call(testing::_)).Times(0);
    charge_point.handle_message(update_firmware);
    testing::Mock::VerifyAndClearExpectations(&update_firmware_request_callback_mock);

    UpdateFirmwareResponse rejected;
    rejected.status = UpdateFirmwareStatusEnum::Rejected;
    EXPECT_CALL(update_firmware_request_callback_mock, Call(testing::_)).WillOnce(testing::Return(rejected));
    charge_point.on_transaction_finished(1, timestamp, MeterValue(), ReasonEnum::StoppedByEV,
                                         TriggerReasonEnum::StopAuthorized, {}, {}, ChargingStateEnum::EVConnected);
    testing::Mock::VerifyAndClearExpectations(&update_firmware_request_callback_mock);

    EXPECT_CALL(all_connectors_unavailable, Call()).Times(1);
    charge_point.on_firmware_update_status_notification(3, FirmwareStatusEnum::InstallScheduled, true);
    testing::Mock::VerifyAndClearExpectations(&all_connectors_unavailable);
    charge_point.stop();
}

class ChargePointFunctionalityTestFixtureV2 : public ChargePointCommonTestFixtureV2 {
public:
    ChargePointFunctionalityTestFixtureV2() :
        uuid_generator(boost::uuids::random_generator()), charge_point(create_charge_point()) {
    }
    ~ChargePointFunctionalityTestFixtureV2() {
    }

    void SetUp() override {
        charge_point->start();
    }

    void TearDown() override {
        charge_point->stop();
    }

    std::string uuid() {
        std::stringstream s;
        s << uuid_generator();
        return s.str();
    }

    template <class T> void call_to_json(json& j, const ocpp::Call<T>& call) {
        j = json::array();
        j.push_back(MessageTypeId::CALL);
        j.push_back(call.uniqueId.get());
        j.push_back(call.msg.get_type());
        j.push_back(json(call.msg));
    }

    template <class T, MessageType M> EnhancedMessage<MessageType> request_to_enhanced_message(const T& req) {
        auto message_id = uuid();
        ocpp::Call<T> call(req);
        EnhancedMessage<MessageType> enhanced_message;
        enhanced_message.uniqueId = message_id;
        enhanced_message.messageType = M;
        enhanced_message.messageTypeId = MessageTypeId::CALL;

        call_to_json(enhanced_message.message, call);

        return enhanced_message;
    }

    std::unique_ptr<TestChargePoint> create_charge_point() {
        auto database_handler = create_database_handler();
        configure_callbacks_with_mocks();
        auto charge_point = std::make_unique<TestChargePoint>(
            create_evse_connector_structure(), device_model, database_handler, create_message_queue(database_handler),
            TEMP_OUTPUT_PATH, std::make_shared<EvseSecurityMock>(), callbacks);
        return charge_point;
    }

    // SmartChargingCtrlr.Available=false leaves the smart charging block unbuilt.
    std::unique_ptr<TestChargePoint>
    create_charge_point_without_smart_charging(std::shared_ptr<DatabaseHandler> database_handler) {
        const auto& available_cv = ControllerComponentVariables::SmartChargingCtrlrAvailable;
        device_model->set_value(available_cv.component, available_cv.variable.value(), AttributeEnum::Actual, "false",
                                "TEST", true);
        return std::make_unique<TestChargePoint>(create_evse_connector_structure(), device_model, database_handler,
                                                 create_message_queue(database_handler), TEMP_OUTPUT_PATH,
                                                 std::make_shared<EvseSecurityMock>(), callbacks);
    }

    boost::uuids::random_generator uuid_generator;
    std::unique_ptr<TestChargePoint> charge_point;
    std::unique_ptr<SmartChargingMock> smart_charging;
};

// Test currently disabled because this is not working now. Should be added to the transaction functional block.
TEST_F(ChargePointFunctionalityTestFixtureV2,
       K05FR05_RequestStartTransactionRequest_SmartChargingCtrlrEnabledTrue_ValidatesTxProfiles) {
    GTEST_SKIP_("Test currently disabled because this is not working now. Should be added to the transaction "
                "functional block.");
    const auto cv = ControllerComponentVariables::SmartChargingCtrlrEnabled;
    this->device_model->set_value(cv.component, cv.variable.value(), AttributeEnum::Actual, "true", "TEST", true);

    auto periods = create_charging_schedule_periods({0, 1, 2});

    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    RequestStartTransactionRequest req;
    req.evseId = DEFAULT_EVSE_ID;
    req.idToken.idToken = "Local";
    req.idToken.type = IdTokenEnumStringType::Local;
    req.chargingProfile = profile;

    auto start_transaction_req =
        request_to_enhanced_message<RequestStartTransactionRequest, MessageType::RequestStartTransaction>(req);

    EXPECT_CALL(*smart_charging, conform_validate_and_add_profile).Times(1);

    charge_point->handle_message(start_transaction_req);
}

// Test currently disabled because this is not working now. Should be added to the transaction functional block.
TEST_F(ChargePointFunctionalityTestFixtureV2,
       K05FR04_RequestStartTransactionRequest_SmartChargingCtrlrEnabledFalse_DoesNotValidateTxProfiles) {
    GTEST_SKIP_("Test currently disabled because this is not working now. Should be added to the transaction "
                "functional block.");
    const auto cv = ControllerComponentVariables::SmartChargingCtrlrEnabled;
    this->device_model->set_value(cv.component, cv.variable.value(), AttributeEnum::Actual, "false", "TEST", true);

    auto periods = create_charging_schedule_periods({0, 1, 2});

    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    RequestStartTransactionRequest req;
    req.evseId = DEFAULT_EVSE_ID;
    req.idToken.idToken = "Local";
    req.idToken.type = IdTokenEnumStringType::Local;
    req.chargingProfile = profile;

    auto start_transaction_req =
        request_to_enhanced_message<RequestStartTransactionRequest, MessageType::RequestStartTransaction>(req);

    EXPECT_CALL(*smart_charging, conform_validate_and_add_profile).Times(0);

    charge_point->handle_message(start_transaction_req);
}

// Test currently disabled because this is not working now. Should be added to the transaction functional block.
TEST_F(ChargePointFunctionalityTestFixtureV2, K02FR05_TransactionEnds_WillDeleteTxProfilesWithTransactionID) {
    GTEST_SKIP_("Test currently disabled because this is not working now. Should be added to the transaction "
                "functional block.");
    auto database_handler = create_database_handler();
    database_handler->open_connection();
    const auto cv = ControllerComponentVariables::ResumeTransactionsOnBoot;
    this->device_model->set_value(cv.component, cv.variable.value(), AttributeEnum::Actual, "true", "TEST", true);
    std::int32_t connector_id = 1;
    std::string session_id = "some-session-id";
    ocpp::DateTime timestamp("2024-01-17T17:00:00");

    charge_point->on_transaction_started(DEFAULT_EVSE_ID, connector_id, session_id, timestamp,
                                         ocpp::v2::TriggerReasonEnum::Authorized, MeterValue(), {}, {}, {}, {},
                                         ChargingStateEnum::EVConnected);
    auto transaction = database_handler->transaction_get(DEFAULT_EVSE_ID);
    ASSERT_THAT(transaction, testing::NotNull());

    EXPECT_CALL(*smart_charging, delete_transaction_tx_profiles(transaction->get_transaction().transactionId.get()));
    charge_point->on_transaction_finished(DEFAULT_EVSE_ID, timestamp, MeterValue(), ReasonEnum::StoppedByEV,
                                          TriggerReasonEnum::StopAuthorized, {}, {}, ChargingStateEnum::EVConnected);
}

TEST_F(ChargePointFunctionalityTestFixtureV2, TransactionFinished_WhenSmartChargingAbsent_ReleasesTransaction) {
    const auto& resume_cv = ControllerComponentVariables::ResumeTransactionsOnBoot;
    device_model->set_value(resume_cv.component, resume_cv.variable.value(), AttributeEnum::Actual, "true", "TEST",
                            true);

    auto database_handler = create_database_handler();
    auto charge_point_without_smart_charging = create_charge_point_without_smart_charging(database_handler);
    charge_point_without_smart_charging->start();

    const std::int32_t connector_id = 1;
    const ocpp::DateTime timestamp("2024-01-17T17:00:00");
    charge_point_without_smart_charging->on_transaction_started(DEFAULT_EVSE_ID, connector_id, "some-session-id",
                                                                timestamp, TriggerReasonEnum::Authorized, MeterValue(),
                                                                {}, {}, {}, {}, ChargingStateEnum::EVConnected);
    ASSERT_THAT(database_handler->transaction_get(DEFAULT_EVSE_ID), testing::NotNull());

    charge_point_without_smart_charging->on_ev_charging_needs(NotifyEVChargingNeedsRequest{});
    charge_point_without_smart_charging->on_transaction_finished(
        DEFAULT_EVSE_ID, timestamp, MeterValue(), ReasonEnum::EVDisconnected, TriggerReasonEnum::EVCommunicationLost,
        {}, {}, ChargingStateEnum::Idle);

    EXPECT_THAT(database_handler->transaction_get(DEFAULT_EVSE_ID), testing::IsNull());
    charge_point_without_smart_charging->stop();
}

TEST_F(ChargePointFunctionalityTestFixtureV2, TransactionFinished_EVDisconnected_UnlocksBasedOnConfigAndConnectivity) {
    const auto& unlock_cv = ControllerComponentVariables::UnlockOnEVSideDisconnect;
    const auto& offline_cv = ControllerComponentVariables::UnlockOnEVSideDisconnectWhenOffline;
    const std::int32_t connector_id = 1;
    const ocpp::DateTime timestamp("2024-01-17T17:00:00");

    UnlockConnectorResponse unlocked_response;
    unlocked_response.status = UnlockStatusEnum::Unlocked;

    // Both false, offline: must not unlock.
    device_model->set_value(unlock_cv.component, unlock_cv.variable.value(), AttributeEnum::Actual, "false", "TEST",
                            true);
    device_model->set_value(offline_cv.component, offline_cv.variable.value(), AttributeEnum::Actual, "false", "TEST",
                            true);
    EXPECT_CALL(unlock_connector_callback_mock, Call(DEFAULT_EVSE_ID, connector_id)).Times(0);
    charge_point->on_transaction_started(DEFAULT_EVSE_ID, connector_id, "s1", timestamp, TriggerReasonEnum::Authorized,
                                         MeterValue(), {}, {}, {}, {}, ChargingStateEnum::EVConnected);
    charge_point->on_transaction_finished(DEFAULT_EVSE_ID, timestamp, MeterValue(), ReasonEnum::EVDisconnected,
                                          TriggerReasonEnum::EVCommunicationLost, {}, {}, ChargingStateEnum::Idle);

    // UnlockOnEVSideDisconnect true: must unlock.
    device_model->set_value(unlock_cv.component, unlock_cv.variable.value(), AttributeEnum::Actual, "true", "TEST",
                            true);
    EXPECT_CALL(unlock_connector_callback_mock, Call(DEFAULT_EVSE_ID, connector_id))
        .WillOnce(testing::Return(unlocked_response));
    charge_point->on_transaction_started(DEFAULT_EVSE_ID, connector_id, "s2", timestamp, TriggerReasonEnum::Authorized,
                                         MeterValue(), {}, {}, {}, {}, ChargingStateEnum::EVConnected);
    charge_point->on_transaction_finished(DEFAULT_EVSE_ID, timestamp, MeterValue(), ReasonEnum::EVDisconnected,
                                          TriggerReasonEnum::EVCommunicationLost, {}, {}, ChargingStateEnum::Idle);

    // UnlockOnEVSideDisconnect false, UnlockOnEVSideDisconnectWhenOffline true, offline: must unlock.
    device_model->set_value(unlock_cv.component, unlock_cv.variable.value(), AttributeEnum::Actual, "false", "TEST",
                            true);
    device_model->set_value(offline_cv.component, offline_cv.variable.value(), AttributeEnum::Actual, "true", "TEST",
                            true);
    EXPECT_CALL(unlock_connector_callback_mock, Call(DEFAULT_EVSE_ID, connector_id))
        .WillOnce(testing::Return(unlocked_response));
    charge_point->on_transaction_started(DEFAULT_EVSE_ID, connector_id, "s3", timestamp, TriggerReasonEnum::Authorized,
                                         MeterValue(), {}, {}, {}, {}, ChargingStateEnum::EVConnected);
    charge_point->on_transaction_finished(DEFAULT_EVSE_ID, timestamp, MeterValue(), ReasonEnum::EVDisconnected,
                                          TriggerReasonEnum::EVCommunicationLost, {}, {}, ChargingStateEnum::Idle);

    // UnlockOnEVSideDisconnect false, UnlockOnEVSideDisconnectWhenOffline true, online: must not unlock.
    auto online_connectivity_manager = std::make_shared<::testing::NiceMock<ConnectivityManagerMock>>();
    ON_CALL(*online_connectivity_manager, is_websocket_connected()).WillByDefault(testing::Return(true));
    auto online_db = create_database_handler();
    online_db->open_connection();
    ocpp::v2::ChargePoint online_charge_point(create_evse_connector_structure(), device_model, online_db,
                                              std::make_shared<EvseSecurityMock>(), online_connectivity_manager, "/tmp",
                                              callbacks);
    online_charge_point.start();
    EXPECT_CALL(unlock_connector_callback_mock, Call(DEFAULT_EVSE_ID, connector_id)).Times(0);
    online_charge_point.on_transaction_started(DEFAULT_EVSE_ID, connector_id, "s4", timestamp,
                                               TriggerReasonEnum::Authorized, MeterValue(), {}, {}, {}, {},
                                               ChargingStateEnum::EVConnected);
    online_charge_point.on_transaction_finished(DEFAULT_EVSE_ID, timestamp, MeterValue(), ReasonEnum::EVDisconnected,
                                                TriggerReasonEnum::EVCommunicationLost, {}, {},
                                                ChargingStateEnum::Idle);
    online_charge_point.stop();

    // Non-EVDisconnected reason with UnlockOnEVSideDisconnect true: must not unlock.
    device_model->set_value(unlock_cv.component, unlock_cv.variable.value(), AttributeEnum::Actual, "true", "TEST",
                            true);
    EXPECT_CALL(unlock_connector_callback_mock, Call(DEFAULT_EVSE_ID, connector_id)).Times(0);
    charge_point->on_transaction_started(DEFAULT_EVSE_ID, connector_id, "s5", timestamp, TriggerReasonEnum::Authorized,
                                         MeterValue(), {}, {}, {}, {}, ChargingStateEnum::EVConnected);
    charge_point->on_transaction_finished(DEFAULT_EVSE_ID, timestamp, MeterValue(), ReasonEnum::StoppedByEV,
                                          TriggerReasonEnum::StopAuthorized, {}, {}, ChargingStateEnum::Idle);
}

// on_der_alarm must no-op (not dereference null) when no DER component exists and der_control is unbuilt.
TEST_F(ChargePointFunctionalityTestFixtureV2, OnDerAlarm_WhenDerControlAbsent_NoOpsWithoutCrash) {
    ocpp::v21::NotifyDERAlarmRequest req;
    req.controlType = ocpp::v2::DERControlEnum::FreqDroop;
    req.timestamp = ocpp::DateTime("2020-01-01T00:00:00Z");
    req.gridEventFault = ocpp::v2::GridEventFaultEnum::OverFrequency;

    EXPECT_NO_FATAL_FAILURE(charge_point->on_der_alarm(req));
}

// The DER block is built only once a component reports Enabled==true. EVSE 2's AC DER component is
// Available==true but Enabled==false at construction, so SetDERControl gets NotImplemented at first and a
// CALLRESULT after Enabled flips true.
TEST_F(ChargePointFunctionalityTestFixtureV2, SetDERControl_BuildsBlockWhenEnabledFlipsTrue) {
    ocpp::v21::SetDERControlRequest req;
    req.isDefault = false;
    req.controlId = "ctrl-lifecycle";
    // Once the block exists the request is accepted: EVSE 2's AC DER component is enabled by then and AC
    // admission accepts all control types. The persisted control is deleted at the end of the test because
    // the handler database is file-backed and shared across tests.
    req.controlType = DERControlEnum::HFMustTrip;
    DERCurve curve;
    curve.priority = 0;
    curve.yUnit = DERUnitEnum::Not_Applicable;
    DERCurvePoints p1;
    p1.x = 0.0f;
    p1.y = 0.0f;
    curve.curveData = {p1};
    req.curve = curve;

    auto build_message = [&]() {
        return request_to_enhanced_message<ocpp::v21::SetDERControlRequest, MessageType::SetDERControl>(req);
    };

    // Enabled==false at construction: block absent, response is a NotImplemented CALLERROR.
    this->sent_messages.clear();
    charge_point->handle_message(build_message());
    ASSERT_FALSE(this->sent_messages.empty());
    const auto& error_response = this->sent_messages.back();
    EXPECT_EQ(error_response.at(MESSAGE_TYPE_ID).get<MessageTypeId>(), MessageTypeId::CALLERROR);
    EXPECT_EQ(error_response.at(CALLERROR_ERROR_CODE).get<std::string>(), "NotImplemented");

    // Flip Enabled true: the registered variable listener builds the block.
    const auto der_enabled_cv = DERComponentVariables::get_ac_component_variable(2, DERComponentVariables::Enabled);
    this->device_model->set_value(der_enabled_cv.component, der_enabled_cv.variable.value(), AttributeEnum::Actual,
                                  "true", "internal", true);

    // Same SetDERControl now reaches the block and is answered with a CALLRESULT (not NotImplemented).
    this->sent_messages.clear();
    charge_point->handle_message(build_message());
    ASSERT_FALSE(this->sent_messages.empty());
    const auto& result_response = this->sent_messages.back();
    EXPECT_EQ(result_response.at(MESSAGE_TYPE_ID).get<MessageTypeId>(), MessageTypeId::CALLRESULT);

    auto cleanup_handler = create_database_handler();
    cleanup_handler->open_connection();
    cleanup_handler->delete_der_control("ctrl-lifecycle");
}

// When the DER block is built (here lazily, once a DER component reports Enabled==true), it self-emits
// the current active set so the provider learns the standing state. The DER_CONTROLS table is empty at
// startup, so the initial emit carries an empty set.
TEST_F(ChargePointFunctionalityTestFixtureV2, DerBlockBuild_EmitsInitialActiveSet) {
    // EVSE 2's AC DER component is Available==true but Enabled==false, so no block (and no emit) yet at
    // construction.
    ASSERT_EQ(this->der_active_directives_emit_count, 0);

    // Flip Enabled true: the registered variable listener builds the block, which self-emits its
    // initial (empty) active set.
    const auto der_enabled_cv = DERComponentVariables::get_ac_component_variable(2, DERComponentVariables::Enabled);
    this->device_model->set_value(der_enabled_cv.component, der_enabled_cv.variable.value(), AttributeEnum::Actual,
                                  "true", "internal", true);

    EXPECT_EQ(this->der_active_directives_emit_count, 1);
    EXPECT_TRUE(this->last_der_active_directives.empty());
}

// Available==true alone must not build the DER block at boot: the Enabled gate (false here) keeps it unbuilt.
TEST_F(ChargePointFunctionalityTestFixtureV2, DerBlock_NotBuiltAtBoot_WhenAvailableTrueButEnabledFalse) {
    // EVSE 2's AC DER component is Available==true, Enabled==false at construction. No block, no emit.
    EXPECT_EQ(this->der_active_directives_emit_count, 0);

    ocpp::v21::SetDERControlRequest req;
    req.isDefault = false;
    req.controlId = "ctrl-boot-gate";
    req.controlType = DERControlEnum::HFMustTrip;
    DERCurve curve;
    curve.priority = 0;
    curve.yUnit = DERUnitEnum::Not_Applicable;
    DERCurvePoints p1;
    p1.x = 0.0f;
    p1.y = 0.0f;
    curve.curveData = {p1};
    req.curve = curve;

    this->sent_messages.clear();
    charge_point->handle_message(
        request_to_enhanced_message<ocpp::v21::SetDERControlRequest, MessageType::SetDERControl>(req));
    ASSERT_FALSE(this->sent_messages.empty());
    const auto& error_response = this->sent_messages.back();
    EXPECT_EQ(error_response.at(MESSAGE_TYPE_ID).get<MessageTypeId>(), MessageTypeId::CALLERROR);
    EXPECT_EQ(error_response.at(CALLERROR_ERROR_CODE).get<std::string>(), "NotImplemented");
}

// Strict opt-in: a DER component with Available==true but no Enabled variable stays disabled, so the
// block is not built at boot (Enabled.value_or(false)).
TEST_F(ChargePointConstructorTestFixtureV2, DerBlock_NotBuiltAtBoot_WhenNoEnabledVariable) {
    configure_callbacks_with_mocks();

    // EVSE 1's DC DER component (from DCDERCtrlr_1.json) has no Enabled variable. Flip its Available true
    // before construction; the missing Enabled must keep the block unbuilt.
    const auto dc_available_cv = DERComponentVariables::get_dc_component_variable(1, DERComponentVariables::Available);
    this->device_model->set_value(dc_available_cv.component, dc_available_cv.variable.value(), AttributeEnum::Actual,
                                  "true", "internal", true);

    ASSERT_EQ(this->der_active_directives_emit_count, 0);

    ocpp::v2::ChargePoint charge_point(evse_connector_structure, device_model, database_handler,
                                       create_message_queue(database_handler), "/tmp", evse_security, callbacks);

    EXPECT_EQ(this->der_active_directives_emit_count, 0);
}

// stop() is the external "stop OCPP communication" control, not destruction: the charge point stays alive
// and restartable, and its owner still gets the disconnect notification. Disarming here raced the deferred
// delivery of that notification and swallowed it.
TEST_F(ChargePointConstructorTestFixtureV2, StopKeepsConnectionCallbacksArmed) {
    configure_callbacks_with_mocks();

    auto connectivity_manager = std::make_shared<::testing::NiceMock<ConnectivityManagerMock>>();
    ON_CALL(*connectivity_manager, is_websocket_connected()).WillByDefault(::testing::Return(false));

    EXPECT_CALL(*connectivity_manager, disarm_connection_callbacks()).Times(0);

    ocpp::v2::ChargePoint charge_point(evse_connector_structure, device_model, database_handler, evse_security,
                                       connectivity_manager, "/tmp", callbacks);

    charge_point.start(BootReasonEnum::PowerUp);
    charge_point.stop();
    charge_point.start(BootReasonEnum::ApplicationReset);
    charge_point.stop();

    // Verify while still alive: destruction is the only disarm site.
    ::testing::Mock::VerifyAndClearExpectations(connectivity_manager.get());
}

namespace {
RegisteredComponent make_extension_component() {
    RegisteredComponent registered;
    registered.component.name = "ExtensionCtrlr";
    RegisteredVariable level;
    level.variable.name = "Level";
    level.characteristics.dataType = DataEnum::integer;
    level.characteristics.supportsMonitoring = true;
    VariableAttribute attribute;
    attribute.mutability = MutabilityEnum::ReadWrite;
    attribute.value = "10";
    level.attributes = {attribute};
    registered.variables = {level};
    return registered;
}

std::size_t monitor_count(DeviceModel& device_model, const RegisteredComponent& registered) {
    std::size_t count = 0;
    for (const auto& data :
         device_model.get_monitors({}, {{registered.component, registered.variables.at(0).variable}})) {
        count += data.variableMonitoring.size();
    }
    return count;
}

SetMonitoringData make_upper_threshold_monitor(const RegisteredComponent& registered) {
    SetMonitoringData request;
    request.component = registered.component;
    request.variable = registered.variables.at(0).variable;
    request.type = MonitorEnum::UpperThreshold;
    request.value = 50;
    request.severity = 3;
    return request;
}
} // namespace

TEST_F(ChargePointConstructorTestFixtureV2, StartRemovesMonitorsOfAbsentVariables) {
    configure_callbacks_with_mocks();
    auto connectivity_manager = std::make_shared<::testing::NiceMock<ConnectivityManagerMock>>();
    ON_CALL(*connectivity_manager, is_websocket_connected()).WillByDefault(::testing::Return(false));

    const std::string owner = "EXT:extension";
    const auto registered = make_extension_component();
    ASSERT_TRUE(device_model->register_components(owner, {registered}, nullptr).rejected.empty());
    ASSERT_EQ(device_model->set_monitors({make_upper_threshold_monitor(registered)}).at(0).status,
              SetMonitoringStatusEnum::Accepted);
    device_model->unregister_components(owner);

    ocpp::v2::ChargePoint charge_point(evse_connector_structure, device_model, database_handler, evse_security,
                                       connectivity_manager, "/tmp", callbacks);
    charge_point.start(BootReasonEnum::PowerUp);
    charge_point.stop();
    ASSERT_TRUE(device_model->register_components(owner, {registered}, nullptr).rejected.empty());
    EXPECT_EQ(monitor_count(*device_model, registered), 0);
}

TEST_F(ChargePointConstructorTestFixtureV2, RestartKeepsMonitorsOfUnregisteredVariables) {
    configure_callbacks_with_mocks();
    auto connectivity_manager = std::make_shared<::testing::NiceMock<ConnectivityManagerMock>>();
    ON_CALL(*connectivity_manager, is_websocket_connected()).WillByDefault(::testing::Return(false));

    const std::string owner = "EXT:extension";
    const auto registered = make_extension_component();
    ASSERT_TRUE(device_model->register_components(owner, {registered}, nullptr).rejected.empty());
    ocpp::v2::ChargePoint charge_point(evse_connector_structure, device_model, database_handler, evse_security,
                                       connectivity_manager, "/tmp", callbacks);
    charge_point.start(BootReasonEnum::PowerUp);
    ASSERT_EQ(device_model->set_monitors({make_upper_threshold_monitor(registered)}).at(0).status,
              SetMonitoringStatusEnum::Accepted);
    charge_point.stop();

    device_model->unregister_components(owner);
    charge_point.start(BootReasonEnum::ApplicationReset);
    charge_point.stop();
    ASSERT_TRUE(device_model->register_components(owner, {registered}, nullptr).rejected.empty());
    EXPECT_EQ(monitor_count(*device_model, registered), 1);
}

// The use-after-free is at destruction: a deferred callback landing while members are destroyed. The
// destructor body runs before any member is gone and blocks on an in-flight callback.
TEST_F(ChargePointConstructorTestFixtureV2, DestructionDisarmsConnectionCallbacks) {
    configure_callbacks_with_mocks();

    auto connectivity_manager = std::make_shared<::testing::NiceMock<ConnectivityManagerMock>>();
    ON_CALL(*connectivity_manager, is_websocket_connected()).WillByDefault(::testing::Return(false));

    {
        ocpp::v2::ChargePoint charge_point(evse_connector_structure, device_model, database_handler, evse_security,
                                           connectivity_manager, "/tmp", callbacks);
        charge_point.start(BootReasonEnum::PowerUp);
        charge_point.stop();

        EXPECT_CALL(*connectivity_manager, disarm_connection_callbacks()).Times(1);
    }
}

// A connect and a disconnect requested while a CALL is in flight both wait for its answer, then apply in the order they
// were requested.
TEST_F(ChargePointConstructorTestFixtureV2, ConnectThenDisconnectAwaitCallInFlightInOrder) {
    configure_callbacks_with_mocks();

    auto connectivity_manager = std::make_shared<::testing::NiceMock<ConnectivityManagerMock>>();
    ON_CALL(*connectivity_manager, is_websocket_connected()).WillByDefault(::testing::Return(false));
    std::function<void(const std::string&)> csms_to_charge_point;
    ON_CALL(*connectivity_manager, set_message_callback(::testing::_))
        .WillByDefault(
            ::testing::Invoke([&csms_to_charge_point](const std::function<void(const std::string&)>& callback) {
                csms_to_charge_point = callback;
            }));

    std::mutex mtx;
    std::condition_variable cv;
    std::optional<std::string> boot_notification_id;
    std::vector<std::string> transport_calls;
    ON_CALL(*connectivity_manager, send_to_websocket(::testing::_))
        .WillByDefault(::testing::Invoke([&](const std::string& message) {
            const auto call = json::parse(message);
            std::lock_guard<std::mutex> lock(mtx);
            if (call.at(MESSAGE_TYPE_ID) == MessageTypeId::CALL && call.at(CALL_ACTION) == "BootNotification" &&
                !boot_notification_id.has_value()) {
                boot_notification_id = call.at(MESSAGE_ID).get<std::string>();
                cv.notify_all();
            }
            return true;
        }));
    ON_CALL(*connectivity_manager, connect(::testing::_))
        .WillByDefault(::testing::Invoke([&](std::optional<std::int32_t>) {
            std::lock_guard<std::mutex> lock(mtx);
            transport_calls.push_back("connect");
            cv.notify_all();
        }));
    ON_CALL(*connectivity_manager, disconnect()).WillByDefault(::testing::Invoke([&]() {
        std::lock_guard<std::mutex> lock(mtx);
        transport_calls.push_back("disconnect");
        cv.notify_all();
    }));

    ocpp::v2::ChargePoint charge_point(evse_connector_structure, device_model, database_handler, evse_security,
                                       connectivity_manager, "/tmp", callbacks);
    charge_point.start(BootReasonEnum::PowerUp, false);
    NetworkConnectionProfile network_connection_profile;
    network_connection_profile.messageTimeout = 30;
    charge_point.on_websocket_connected(1, network_connection_profile, OcppProtocolVersion::v201);

    std::string in_flight_id;
    {
        std::unique_lock<std::mutex> lock(mtx);
        ASSERT_TRUE(cv.wait_for(lock, std::chrono::seconds(5), [&] { return boot_notification_id.has_value(); }));
        in_flight_id = boot_notification_id.value();
    }

    charge_point.connect_websocket();
    charge_point.disconnect_websocket();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    {
        std::lock_guard<std::mutex> lock(mtx);
        EXPECT_TRUE(transport_calls.empty());
    }

    const json accepted = {{"currentTime", ocpp::DateTime().to_rfc3339()}, {"interval", 300}, {"status", "Accepted"}};
    csms_to_charge_point(json{MessageTypeId::CALLRESULT, in_flight_id, accepted}.dump());
    {
        std::unique_lock<std::mutex> lock(mtx);
        EXPECT_TRUE(cv.wait_for(lock, std::chrono::seconds(2), [&] { return transport_calls.size() >= 2; }));
        EXPECT_EQ(transport_calls, (std::vector<std::string>{"connect", "disconnect"}));
    }

    charge_point.stop();
}

// Invalid payloads, sent over the websocket of a registered charging station: an integer beyond the
// int32 range, one beyond the uint64 range, which nlohmann parses as a double, and a float.
TEST_F(ChargePointConstructorTestFixtureV2, OutOfRangeIntegerInCallIsAnsweredWithFormationViolation) {
    configure_callbacks_with_mocks();

    auto connectivity_manager = std::make_shared<::testing::NiceMock<ConnectivityManagerMock>>();
    ON_CALL(*connectivity_manager, is_websocket_connected()).WillByDefault(::testing::Return(false));
    std::function<void(const std::string&)> csms_to_charge_point;
    ON_CALL(*connectivity_manager, set_message_callback(::testing::_))
        .WillByDefault(
            ::testing::Invoke([&csms_to_charge_point](const std::function<void(const std::string&)>& callback) {
                csms_to_charge_point = callback;
            }));

    std::mutex mtx;
    std::condition_variable cv;
    std::optional<std::string> boot_notification_id;
    std::map<std::string, json> answers;
    ON_CALL(*connectivity_manager, send_to_websocket(::testing::_))
        .WillByDefault(::testing::Invoke([&](const std::string& message) {
            const auto frame = json::parse(message);
            std::lock_guard<std::mutex> lock(mtx);
            if (frame.at(MESSAGE_TYPE_ID) == MessageTypeId::CALL && frame.at(CALL_ACTION) == "BootNotification" &&
                !boot_notification_id.has_value()) {
                boot_notification_id = frame.at(MESSAGE_ID).get<std::string>();
            } else if (frame.at(MESSAGE_TYPE_ID) == MessageTypeId::CALLRESULT ||
                       frame.at(MESSAGE_TYPE_ID) == MessageTypeId::CALLERROR) {
                answers[frame.at(MESSAGE_ID).get<std::string>()] = frame;
            }
            cv.notify_all();
            return true;
        }));
    const auto wait_for_answer = [&](const std::string& message_id) -> std::optional<json> {
        std::unique_lock<std::mutex> lock(mtx);
        if (!cv.wait_for(lock, std::chrono::seconds(5), [&] { return answers.count(message_id) > 0; })) {
            return std::nullopt;
        }
        return answers.at(message_id);
    };

    ocpp::v2::ChargePoint charge_point(evse_connector_structure, device_model, database_handler, evse_security,
                                       connectivity_manager, "/tmp", callbacks);
    charge_point.start(BootReasonEnum::PowerUp, false);
    NetworkConnectionProfile network_connection_profile;
    network_connection_profile.messageTimeout = 30;
    charge_point.on_websocket_connected(1, network_connection_profile, OcppProtocolVersion::v201);

    std::string boot_id;
    {
        std::unique_lock<std::mutex> lock(mtx);
        ASSERT_TRUE(cv.wait_for(lock, std::chrono::seconds(5), [&] { return boot_notification_id.has_value(); }));
        boot_id = boot_notification_id.value();
    }
    const json accepted = {{"currentTime", ocpp::DateTime().to_rfc3339()}, {"interval", 300}, {"status", "Accepted"}};
    csms_to_charge_point(json{MessageTypeId::CALLRESULT, boot_id, accepted}.dump());

    for (const auto& [message_id, payload] : std::vector<std::pair<std::string, std::string>>{
             {"beyond-int32", R"({"operationalStatus":"Inoperative","evse":{"id":2147483648}})"},
             {"beyond-uint64", R"({"operationalStatus":"Inoperative","evse":{"id":100000000000000000000000}})"},
             {"float", R"({"operationalStatus":"Inoperative","evse":{"id":1.0}})"},
         }) {
        csms_to_charge_point(R"([2, ")" + message_id + R"(", "ChangeAvailability", )" + payload + "]");
        const auto answer = wait_for_answer(message_id);
        ASSERT_TRUE(answer.has_value()) << "no answer to " << payload;
        EXPECT_EQ(answer->at(MESSAGE_TYPE_ID), MessageTypeId::CALLERROR) << payload;
        EXPECT_EQ(answer->at(CALLERROR_ERROR_CODE), "FormationViolation") << payload;
    }

    csms_to_charge_point(R"([2, "in-range", "ChangeAvailability", {"operationalStatus":"Operative","evse":{"id":1}}])");
    const auto answer = wait_for_answer("in-range");
    ASSERT_TRUE(answer.has_value());
    EXPECT_EQ(answer->at(MESSAGE_TYPE_ID), MessageTypeId::CALLRESULT);

    charge_point.stop();
}

/// \brief Stands in for the CSMS transport: collects what the message queue sends so the test can answer it
class FakeCsmsTransport {
public:
    bool send(const json& message) {
        {
            const std::lock_guard<std::mutex> lock(this->mutex);
            this->outbox.push_back(message);
        }
        this->outbox_changed.notify_all();
        return true;
    }

    std::optional<json> next_sent_message(std::chrono::seconds timeout) {
        std::unique_lock<std::mutex> lock(this->mutex);
        if (!this->outbox_changed.wait_for(lock, timeout, [this] { return !this->outbox.empty(); })) {
            return std::nullopt;
        }
        const json message = this->outbox.front();
        this->outbox.pop_front();
        return message;
    }

private:
    std::mutex mutex;
    std::condition_variable outbox_changed;
    std::deque<json> outbox;
};

/// \brief A registered charging station whose outgoing CALLs the test answers through the real message queue
class ChargePointCsmsReplyTestFixtureV2 : public ChargePointCommonTestFixtureV2,
                                          public testing::WithParamInterface<const char*> {
public:
    void SetUp() override {
        configure_callbacks_with_mocks();
        auto database_handler = create_database_handler();
        message_queue = std::make_shared<MessageQueue<v2::MessageType>>(
            [this](json message) -> bool { return this->csms.send(message); }, MessageQueueConfig<v2::MessageType>{},
            database_handler);
        charge_point = std::make_unique<TestChargePoint>(
            create_evse_connector_structure(), device_model, database_handler, message_queue, TEMP_OUTPUT_PATH,
            std::make_shared<testing::NiceMock<EvseSecurityMock>>(), callbacks);
        message_queue->start();
        message_queue->resume(std::chrono::seconds(0));
        charge_point->handle_message(boot_notification_accepted());
    }

    void TearDown() override {
        charge_point->stop();
    }

    static EnhancedMessage<MessageType> boot_notification_accepted() {
        BootNotificationResponse response;
        response.currentTime = ocpp::DateTime();
        response.interval = 0;
        response.status = RegistrationStatusEnum::Accepted;

        EnhancedMessage<MessageType> enhanced_message;
        enhanced_message.messageType = MessageType::BootNotificationResponse;
        enhanced_message.messageTypeId = MessageTypeId::CALLRESULT;
        enhanced_message.message = json(CallResult<BootNotificationResponse>(response, MessageId("boot")));
        return enhanced_message;
    }

    /// \brief Answers every CALL the charging station sends. GetCertificateStatus is answered with \p payload, every
    /// other CALL with an empty payload.
    /// \return true once GetCertificateStatus was answered, false when it did not arrive in time
    bool answer_calls_until_get_certificate_status(const std::string& payload) {
        while (const auto call = csms.next_sent_message(std::chrono::seconds(5))) {
            const std::string message_id = call->at(MESSAGE_ID);
            const bool is_get_certificate_status = call->at(CALL_ACTION) == "GetCertificateStatus";
            const std::string reply_payload = is_get_certificate_status ? payload : "{}";
            message_queue->receive(R"([3, ")" + message_id + R"(", )" + reply_payload + "]");
            if (is_get_certificate_status) {
                return true;
            }
        }
        return false;
    }

    FakeCsmsTransport csms;
    std::shared_ptr<MessageQueue<v2::MessageType>> message_queue;
    std::unique_ptr<TestChargePoint> charge_point;
};

/// \brief A CALLRESULT for GetCertificateStatus without a usable status must be reported to the OcspUpdater as a
/// Failed response instead of escaping as an exception
TEST_P(ChargePointCsmsReplyTestFixtureV2, MalformedGetCertificateStatusResponse_YieldsFailedResponse) {
    const std::string payload = GetParam();

    auto response_future = std::async(std::launch::async, [this] {
        GetCertificateStatusRequest request;
        request.ocspRequestData.hashAlgorithm = HashAlgorithmEnum::SHA256;
        request.ocspRequestData.issuerNameHash = "issuerHash";
        request.ocspRequestData.issuerKeyHash = "issuerKey";
        request.ocspRequestData.serialNumber = "serial";
        request.ocspRequestData.responderURL = "responder";
        return charge_point->get_certificate_status_from_csms(request);
    });

    ASSERT_TRUE(answer_calls_until_get_certificate_status(payload))
        << "charging station did not send GetCertificateStatus";

    try {
        const GetCertificateStatusResponse response = response_future.get();
        EXPECT_EQ(response.status, GetCertificateStatusEnum::Failed);
    } catch (const std::exception& e) {
        ADD_FAILURE() << "get_certificate_status_from_csms threw: " << e.what();
    }
}

/// \brief A registered charging station whose DataTransfer handler throws
class ChargePointThrowingHandlerTestFixtureV2 : public ChargePointCsmsReplyTestFixtureV2 {
public:
    void SetUp() override {
        callbacks.data_transfer_callback = [](const DataTransferRequest&) -> DataTransferResponse {
            throw std::runtime_error("simulated handler failure");
        };
        ChargePointCsmsReplyTestFixtureV2::SetUp();
    }
};

TEST_F(ChargePointThrowingHandlerTestFixtureV2, ExceptionWhileHandlingACall_IsAnsweredWithInternalError) {
    const json request = json::array({2, "throws", "DataTransfer", {{"vendorId", "test"}}});

    EXPECT_NO_THROW(charge_point->message_callback(request.dump()));

    while (const auto sent = csms.next_sent_message(std::chrono::seconds(5))) {
        if (sent->at(MESSAGE_TYPE_ID) == 4 and sent->at(MESSAGE_ID) == "throws") {
            EXPECT_EQ(sent->at(2), "InternalError");
            EXPECT_EQ(sent->at(3), "simulated handler failure");
            return;
        }
    }
    FAIL() << "the request was not answered with a CALLERROR";
}

INSTANTIATE_TEST_SUITE_P(MalformedPayloads, ChargePointCsmsReplyTestFixtureV2,
                         testing::Values("{}", "12345", R"("Accepted")", R"({"status": null})",
                                         R"({"status": "test"})"));

/// \brief A registered charging station whose CSMS connection moves to another network connection slot without a
/// reboot (B10.FR.10). BootNotification.req is answered by the test, every other CALL by a responder thread.
class ChargePointProfileSwitchTestV2 : public ChargePointConstructorTestFixtureV2,
                                       public ::testing::WithParamInterface<OcppProtocolVersion> {
protected:
    struct SentCall {
        std::string action;
        std::string unique_id;
        json payload;
    };

    static constexpr int SLOT_1 = 1;
    static constexpr int SLOT_2 = 2;
    static constexpr auto WAIT_TIMEOUT = std::chrono::seconds(5);
    static constexpr auto SETTLE_TIME = std::chrono::milliseconds(1000);

    ChargePointProfileSwitchTestV2() :
        connectivity_manager(std::make_shared<::testing::NiceMock<ConnectivityManagerMock>>()) {
        configure_callbacks_with_mocks();
        ON_CALL(*connectivity_manager, is_websocket_connected()).WillByDefault(::testing::Return(false));
        ON_CALL(*connectivity_manager, set_message_callback(::testing::_))
            .WillByDefault(::testing::Invoke(
                [this](const std::function<void(const std::string&)>& callback) { csms_to_charge_point = callback; }));
        ON_CALL(*connectivity_manager, send_to_websocket(::testing::_))
            .WillByDefault(::testing::Invoke([this](const std::string& message) { return record(message); }));
        ON_CALL(*connectivity_manager, confirm_successful_connection()).WillByDefault(::testing::Invoke([this]() {
            confirmations += 1;
        }));
        responder = std::thread([this]() { run_responder(); });
    }

    void TearDown() override {
        if (charge_point != nullptr) {
            charge_point->stop();
        }
        {
            const std::lock_guard<std::mutex> lock(mtx);
            stop_responder = true;
        }
        cv.notify_all();
        if (responder.joinable()) {
            responder.join();
        }
        charge_point.reset();
    }

    bool record(const std::string& message) {
        const auto frame = json::parse(message, nullptr, false);
        if (frame.is_discarded() or not frame.is_array() or frame.at(MESSAGE_TYPE_ID) != MessageTypeId::CALL) {
            return true;
        }
        const std::string action = frame.at(CALL_ACTION);
        const std::string unique_id = frame.at(MESSAGE_ID);
        {
            const std::lock_guard<std::mutex> lock(mtx);
            sent.push_back({action, unique_id, frame.at(CALL_PAYLOAD)});
            if (action != "BootNotification") {
                json payload = json::object();
                if (action == "Heartbeat") {
                    payload["currentTime"] = ocpp::DateTime().to_rfc3339();
                }
                pending_responses.push_back(json{MessageTypeId::CALLRESULT, unique_id, payload});
            }
        }
        cv.notify_all();
        return true;
    }

    void run_responder() {
        while (true) {
            json response;
            {
                std::unique_lock<std::mutex> lock(mtx);
                cv.wait(lock, [this]() { return stop_responder or not pending_responses.empty(); });
                if (stop_responder) {
                    return;
                }
                response = pending_responses.front();
                pending_responses.pop_front();
            }
            if (csms_to_charge_point) {
                csms_to_charge_point(response.dump());
            }
        }
    }

    std::vector<SentCall> sent_calls() {
        const std::lock_guard<std::mutex> lock(mtx);
        return sent;
    }

    std::size_t count_locked(const std::string& action) const {
        return static_cast<std::size_t>(
            std::count_if(sent.begin(), sent.end(), [&action](const SentCall& call) { return call.action == action; }));
    }

    std::size_t count(const std::string& action) {
        const std::lock_guard<std::mutex> lock(mtx);
        return count_locked(action);
    }

    /// \brief Waits until \p n CALLs with \p action were sent and returns the \p n th one.
    std::optional<SentCall> wait_for(const std::string& action, std::size_t n) {
        std::unique_lock<std::mutex> lock(mtx);
        if (not cv.wait_for(lock, WAIT_TIMEOUT, [&]() { return count_locked(action) >= n; })) {
            return std::nullopt;
        }
        std::size_t seen = 0;
        for (const auto& call : sent) {
            if (call.action == action and ++seen == n) {
                return call;
            }
        }
        return std::nullopt;
    }

    /// \brief Waits until more than \p index CALLs were sent and returns the one at \p index .
    std::optional<SentCall> wait_for_call_at(std::size_t index) {
        std::unique_lock<std::mutex> lock(mtx);
        if (not cv.wait_for(lock, WAIT_TIMEOUT, [&]() { return sent.size() > index; })) {
            return std::nullopt;
        }
        return sent.at(index);
    }

    /// \brief Waits until every CALL other than BootNotification.req was answered and no new CALL followed.
    void wait_until_idle() {
        std::size_t last_size = 0;
        int quiet_rounds = 0;
        const auto deadline = std::chrono::steady_clock::now() + WAIT_TIMEOUT;
        while (quiet_rounds < 3 and std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            const std::lock_guard<std::mutex> lock(mtx);
            if (pending_responses.empty() and sent.size() == last_size) {
                quiet_rounds += 1;
            } else {
                quiet_rounds = 0;
            }
            last_size = sent.size();
        }
    }

    void accept_boot(const std::string& unique_id) {
        answer_boot(unique_id, RegistrationStatusEnum::Accepted, 300);
    }

    void answer_boot(const std::string& unique_id, const RegistrationStatusEnum status, const int interval) {
        const json response = {{"currentTime", ocpp::DateTime().to_rfc3339()},
                               {"interval", interval},
                               {"status", conversions::registration_status_enum_to_string(status)}};
        csms_to_charge_point(json{MessageTypeId::CALLRESULT, unique_id, response}.dump());
    }

    /// \brief Switches to another slot with a SecurityEventNotification.req queued, answers the first
    /// BootNotification.req with \p first_answer and checks that the queued message and the confirmation of the new
    /// slot both wait until the retried BootNotification.req is accepted.
    void expect_held_until_accepted_after(const RegistrationStatusEnum first_answer) {
        register_on_slot(SLOT_1);
        const auto confirmations_before_switch = confirmations.load();

        charge_point->on_websocket_disconnected(SLOT_1, profile());
        const auto security_events_before_switch = count("SecurityEventNotification");
        charge_point->on_security_event(CiString<50>(ocpp::security_events::SETTINGSYSTEMTIME), std::nullopt, true);
        charge_point->on_websocket_connected(SLOT_2, profile(), GetParam());

        const auto first_boot = wait_for("BootNotification", 2);
        ASSERT_TRUE(first_boot.has_value()) << "no BootNotification.req after switching configuration slot";
        answer_boot(first_boot->unique_id, first_answer, 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        EXPECT_EQ(count("SecurityEventNotification"), security_events_before_switch)
            << "a queued message was sent while the registration was not accepted";
        EXPECT_EQ(confirmations.load(), confirmations_before_switch)
            << "configuration slot " << SLOT_2 << " was confirmed before its CSMS accepted the charging station";

        const auto retried_boot = wait_for("BootNotification", 3);
        ASSERT_TRUE(retried_boot.has_value()) << "the BootNotification.req was not retried";
        EXPECT_EQ(retried_boot->payload.at("reason"), "Unknown")
            << "the retried BootNotification.req does not keep the reason of the re-registration";
        accept_boot(retried_boot->unique_id);
        EXPECT_TRUE(wait_for("SecurityEventNotification", security_events_before_switch + 1).has_value())
            << "the queued message was not released once the registration was accepted";
        wait_until_idle();
        EXPECT_GT(confirmations.load(), confirmations_before_switch)
            << "configuration slot " << SLOT_2 << " was not confirmed after its CSMS accepted the charging station";
    }

    NetworkConnectionProfile profile(const std::string& ocpp_csms_url = "ws://csms.example.com") const {
        NetworkConnectionProfile network_connection_profile;
        network_connection_profile.messageTimeout = 30;
        network_connection_profile.ocppCsmsUrl = ocpp_csms_url;
        network_connection_profile.securityProfile = 1;
        return network_connection_profile;
    }

    void create_charge_point() {
        charge_point = std::make_unique<ChargePoint>(evse_connector_structure, device_model, database_handler,
                                                     evse_security, connectivity_manager, "/tmp", callbacks);
    }

    /// \brief Boots, connects on \p slot , gets accepted and records \p slot as the last confirmed network
    /// connection slot, which the mocked connectivity manager does not persist itself.
    void register_on_slot(const int slot) {
        create_charge_point();
        charge_point->start(BootReasonEnum::PowerUp, false);
        charge_point->on_websocket_connected(slot, profile(), GetParam());
        const auto boot = wait_for("BootNotification", 1);
        ASSERT_TRUE(boot.has_value()) << "no BootNotification.req after start";
        accept_boot(boot->unique_id);
        wait_until_idle();
        device_model->set_active_network_profile_slot(slot, "test");
    }

    void switch_to_slot(const int from, const int to) {
        charge_point->on_websocket_disconnected(from, profile());
        charge_point->on_websocket_connected(to, profile(), GetParam());
    }

    std::shared_ptr<::testing::NiceMock<ConnectivityManagerMock>> connectivity_manager;
    std::unique_ptr<ChargePoint> charge_point;
    std::function<void(const std::string&)> csms_to_charge_point;
    std::atomic<int> confirmations{0};

    std::mutex mtx;
    std::condition_variable cv;
    std::vector<SentCall> sent;
    std::deque<json> pending_responses;
    std::thread responder;
    bool stop_responder{false};
};

// B10.FR.10: after connecting through a different NetworkConnectionProfile the charging station re-establishes its
// registration with a BootNotification.req, even though it did not reboot.
TEST_P(ChargePointProfileSwitchTestV2, SwitchToDifferentSlotSendsBootNotification) {
    register_on_slot(SLOT_1);

    switch_to_slot(SLOT_1, SLOT_2);

    EXPECT_TRUE(wait_for("BootNotification", 2).has_value())
        << "B10.FR.10: no BootNotification.req after switching from configuration slot " << SLOT_1 << " to " << SLOT_2;
}

// Messages queued before the switch reach the CSMS behind the new profile only once it accepted the charging station.
TEST_P(ChargePointProfileSwitchTestV2, SwitchToDifferentSlotSendsBootNotificationFirst) {
    register_on_slot(SLOT_1);

    charge_point->on_websocket_disconnected(SLOT_1, profile());
    const auto calls_before_switch = sent_calls().size();
    const auto security_events_before_switch = count("SecurityEventNotification");
    charge_point->on_security_event(CiString<50>(ocpp::security_events::SETTINGSYSTEMTIME), std::nullopt, true);
    charge_point->on_websocket_connected(SLOT_2, profile(), GetParam());

    const auto first = wait_for_call_at(calls_before_switch);
    ASSERT_TRUE(first.has_value()) << "nothing was sent after switching configuration slot";
    EXPECT_EQ(first->action, "BootNotification")
        << "B10.FR.10: " << first->action
        << " was sent to the CSMS behind the new profile before the BootNotification.req";

    if (first->action == "BootNotification") {
        accept_boot(first->unique_id);
        EXPECT_TRUE(wait_for("SecurityEventNotification", security_events_before_switch + 1).has_value())
            << "the queued SecurityEventNotification.req was not released after the BootNotification was accepted";
    }
}

// The new slot only becomes the confirmed (last successful) one once the CSMS behind it accepted the charging station.
TEST_P(ChargePointProfileSwitchTestV2, SwitchToDifferentSlotDefersConfirmUntilAccepted) {
    register_on_slot(SLOT_1);
    const auto confirmations_before_switch = confirmations.load();

    switch_to_slot(SLOT_1, SLOT_2);
    std::this_thread::sleep_for(SETTLE_TIME);

    EXPECT_EQ(confirmations.load(), confirmations_before_switch)
        << "configuration slot " << SLOT_2 << " was confirmed before its CSMS accepted the charging station";

    const auto boot = wait_for("BootNotification", 2);
    ASSERT_TRUE(boot.has_value()) << "B10.FR.10: no BootNotification.req after switching configuration slot";
    accept_boot(boot->unique_id);
    wait_until_idle();
    EXPECT_GT(confirmations.load(), confirmations_before_switch)
        << "configuration slot " << SLOT_2 << " was not confirmed after its CSMS accepted the charging station";
}

// A Pending answer from the CSMS behind the new profile keeps the queued messages held until it accepts.
TEST_P(ChargePointProfileSwitchTestV2, SwitchToDifferentSlotPendingHoldsQueuedMessages) {
    expect_held_until_accepted_after(RegistrationStatusEnum::Pending);
}

// A Rejected answer from the CSMS behind the new profile keeps the queued messages held until it accepts.
TEST_P(ChargePointProfileSwitchTestV2, SwitchToDifferentSlotRejectedHoldsQueuedMessages) {
    expect_held_until_accepted_after(RegistrationStatusEnum::Rejected);
}

// Part 4 section 5.3: reconnecting through the same profile does not repeat the BootNotification.req.
// SetNetworkProfile may point the registered slot itself at another CSMS, which does not know the charging station
// either.
TEST_P(ChargePointProfileSwitchTestV2, SameSlotWithNewCsmsUrlSendsBootNotification) {
    register_on_slot(SLOT_1);

    charge_point->on_websocket_disconnected(SLOT_1, profile());
    charge_point->on_websocket_connected(SLOT_1, profile("ws://other-csms.example.com"), GetParam());

    const auto boot = wait_for("BootNotification", 2);
    ASSERT_TRUE(boot.has_value()) << "B10.FR.10: no BootNotification.req after connecting to another CSMS through "
                                     "the same configuration slot";
    EXPECT_EQ(boot->payload.at("reason"), "Unknown");
}

// The same CSMS URL can be written with another case, without a scheme or with a trailing slash.
TEST_P(ChargePointProfileSwitchTestV2, SameSlotWithEquivalentCsmsUrlDoesNotSendBootNotification) {
    register_on_slot(SLOT_1);

    charge_point->on_websocket_disconnected(SLOT_1, profile());
    charge_point->on_websocket_connected(SLOT_1, profile("CSMS.example.com:80/"), GetParam());
    std::this_thread::sleep_for(SETTLE_TIME);

    EXPECT_EQ(count("BootNotification"), 1);
}

// The message queue does not send a BootNotification.req again once the CSMS answered it. When the charging station
// cannot read the answer it is still not registered, so it asks again after the retry interval.
TEST_P(ChargePointProfileSwitchTestV2, UnreadableBootNotificationResponseIsRetried) {
    register_on_slot(SLOT_1);
    switch_to_slot(SLOT_1, SLOT_2);
    const auto first_boot = wait_for("BootNotification", 2);
    ASSERT_TRUE(first_boot.has_value()) << "no BootNotification.req after switching configuration slot";
    answer_boot(first_boot->unique_id, RegistrationStatusEnum::Pending, 1);
    const auto second_boot = wait_for("BootNotification", 3);
    ASSERT_TRUE(second_boot.has_value()) << "the BootNotification.req was not retried";

    const json unreadable = {
        {"currentTime", ocpp::DateTime().to_rfc3339()}, {"interval", 1}, {"status", "NotARegistrationStatus"}};
    csms_to_charge_point(json{MessageTypeId::CALLRESULT, second_boot->unique_id, unreadable}.dump());

    const auto third_boot = wait_for("BootNotification", 4);
    ASSERT_TRUE(third_boot.has_value())
        << "no BootNotification.req after a BootNotificationResponse that could not be read";
    accept_boot(third_boot->unique_id);
    wait_until_idle();
}

TEST_P(ChargePointProfileSwitchTestV2, ReconnectOnSameSlotDoesNotSendBootNotification) {
    register_on_slot(SLOT_1);

    switch_to_slot(SLOT_1, SLOT_1);
    std::this_thread::sleep_for(SETTLE_TIME);

    EXPECT_EQ(count("BootNotification"), 1);
}

// The BootNotification.req sent at start-up already registers the charging station on whichever slot it connects
// through first, so connecting on a slot other than the persisted one does not add a second one.
TEST_P(ChargePointProfileSwitchTestV2, FirstConnectionOnDifferentPersistedSlotSendsSingleBootNotification) {
    device_model->set_active_network_profile_slot(SLOT_1, "test");
    create_charge_point();
    charge_point->start(BootReasonEnum::PowerUp, false);
    charge_point->on_websocket_connected(SLOT_2, profile(), GetParam());

    const auto boot = wait_for("BootNotification", 1);
    ASSERT_TRUE(boot.has_value()) << "no BootNotification.req after start";
    accept_boot(boot->unique_id);
    wait_until_idle();

    EXPECT_EQ(count("BootNotification"), 1);
}

// The CSMS behind the new profile answered Pending, so the charging station is not registered there. Falling back to
// the profile whose CSMS accepted it before is again a different profile: it registers again at once instead of
// holding queued messages until the retry interval of the other CSMS expires.
TEST_P(ChargePointProfileSwitchTestV2, FallbackAfterPendingSendsBootNotificationAtOnce) {
    register_on_slot(SLOT_1);

    switch_to_slot(SLOT_1, SLOT_2);
    const auto boot_on_slot_2 = wait_for("BootNotification", 2);
    ASSERT_TRUE(boot_on_slot_2.has_value()) << "no BootNotification.req after switching configuration slot";
    answer_boot(boot_on_slot_2->unique_id, RegistrationStatusEnum::Pending, 3600);

    switch_to_slot(SLOT_2, SLOT_1);
    const auto boot_on_slot_1 = wait_for("BootNotification", 3);
    ASSERT_TRUE(boot_on_slot_1.has_value())
        << "no BootNotification.req after falling back to configuration slot " << SLOT_1;
    EXPECT_EQ(boot_on_slot_1->payload.at("reason"), "Unknown");
    accept_boot(boot_on_slot_1->unique_id);
}

// The connection is lost before the CSMS behind the new profile answers the BootNotification.req. After falling back
// to the profile whose CSMS accepted the charging station, the BootNotification.req goes out at once and its
// acceptance releases the queued messages.
TEST_P(ChargePointProfileSwitchTestV2, UnansweredBootNotificationIsResentAfterFallback) {
    register_on_slot(SLOT_1);

    charge_point->on_websocket_disconnected(SLOT_1, profile());
    const auto security_events_before_switch = count("SecurityEventNotification");
    charge_point->on_security_event(CiString<50>(ocpp::security_events::SETTINGSYSTEMTIME), std::nullopt, true);
    charge_point->on_websocket_connected(SLOT_2, profile(), GetParam());
    ASSERT_TRUE(wait_for("BootNotification", 2).has_value())
        << "no BootNotification.req after switching configuration slot";

    switch_to_slot(SLOT_2, SLOT_1);
    const auto resent = wait_for("BootNotification", 3);
    ASSERT_TRUE(resent.has_value()) << "the unanswered BootNotification.req was not resent after falling back";
    EXPECT_EQ(resent->payload.at("reason"), "Unknown");
    EXPECT_EQ(count("SecurityEventNotification"), security_events_before_switch)
        << "a queued message was sent before the registration was accepted";

    accept_boot(resent->unique_id);
    EXPECT_TRUE(wait_for("SecurityEventNotification", security_events_before_switch + 1).has_value())
        << "the queued message was not released once the registration was accepted";
}

// The connection is lost before the CSMS behind the new profile answers, and the charging station connects through
// a third profile. The BootNotification.req lost with the connection and the one for the third profile are one
// registration, so its CSMS receives a single BootNotification.req.
TEST_P(ChargePointProfileSwitchTestV2, SwitchWithUnansweredBootNotificationSendsSingleBootNotification) {
    constexpr int SLOT_3 = 3;
    register_on_slot(SLOT_1);

    switch_to_slot(SLOT_1, SLOT_2);
    ASSERT_TRUE(wait_for("BootNotification", 2).has_value())
        << "no BootNotification.req after switching configuration slot";

    switch_to_slot(SLOT_2, SLOT_3);
    const auto boot_on_slot_3 = wait_for("BootNotification", 3);
    ASSERT_TRUE(boot_on_slot_3.has_value())
        << "no BootNotification.req after switching to configuration slot " << SLOT_3;
    accept_boot(boot_on_slot_3->unique_id);
    std::this_thread::sleep_for(SETTLE_TIME);
    EXPECT_EQ(count("BootNotification"), 3)
        << "the CSMS behind configuration slot " << SLOT_3 << " received more than one BootNotification.req";
}

// As after Pending, a CSMS that answered Rejected does not know the charging station, so falling back to the profile
// whose CSMS accepted it registers again at once.
TEST_P(ChargePointProfileSwitchTestV2, FallbackAfterRejectedSendsBootNotificationAtOnce) {
    register_on_slot(SLOT_1);

    switch_to_slot(SLOT_1, SLOT_2);
    const auto boot_on_slot_2 = wait_for("BootNotification", 2);
    ASSERT_TRUE(boot_on_slot_2.has_value()) << "no BootNotification.req after switching configuration slot";
    answer_boot(boot_on_slot_2->unique_id, RegistrationStatusEnum::Rejected, 3600);

    switch_to_slot(SLOT_2, SLOT_1);
    const auto boot_on_slot_1 = wait_for("BootNotification", 3);
    ASSERT_TRUE(boot_on_slot_1.has_value())
        << "no BootNotification.req after falling back to configuration slot " << SLOT_1;
    EXPECT_EQ(boot_on_slot_1->payload.at("reason"), "Unknown");
    accept_boot(boot_on_slot_1->unique_id);
}

// The BootNotification.req sent at once after falling back replaces the retry scheduled by the Pending answer of the
// other CSMS, which therefore sends nothing when its interval expires.
TEST_P(ChargePointProfileSwitchTestV2, FallbackAfterPendingCancelsScheduledRetry) {
    register_on_slot(SLOT_1);

    switch_to_slot(SLOT_1, SLOT_2);
    const auto boot_on_slot_2 = wait_for("BootNotification", 2);
    ASSERT_TRUE(boot_on_slot_2.has_value()) << "no BootNotification.req after switching configuration slot";
    answer_boot(boot_on_slot_2->unique_id, RegistrationStatusEnum::Pending, 1);

    switch_to_slot(SLOT_2, SLOT_1);
    const auto boot_on_slot_1 = wait_for("BootNotification", 3);
    ASSERT_TRUE(boot_on_slot_1.has_value())
        << "no BootNotification.req after falling back to configuration slot " << SLOT_1;
    accept_boot(boot_on_slot_1->unique_id);

    std::this_thread::sleep_for(std::chrono::milliseconds(2500));
    EXPECT_EQ(count("BootNotification"), 3)
        << "the retry scheduled by the Pending answer still sent a BootNotification";
}

// Reconnecting through the same profile while Pending keeps the retry interval the CSMS asked for: no
// BootNotification.req goes out at once, and the scheduled retry still does.
TEST_P(ChargePointProfileSwitchTestV2, ReconnectOnSameSlotWhilePendingKeepsRetryInterval) {
    create_charge_point();
    charge_point->start(BootReasonEnum::PowerUp, false);
    charge_point->on_websocket_connected(SLOT_1, profile(), GetParam());
    const auto boot = wait_for("BootNotification", 1);
    ASSERT_TRUE(boot.has_value()) << "no BootNotification.req after start";
    answer_boot(boot->unique_id, RegistrationStatusEnum::Pending, 2);

    switch_to_slot(SLOT_1, SLOT_1);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    EXPECT_EQ(count("BootNotification"), 1) << "a reconnect while Pending sent a BootNotification.req at once";

    const auto retried = wait_for("BootNotification", 2);
    ASSERT_TRUE(retried.has_value()) << "the BootNotification.req scheduled by the Pending answer was not sent";
    EXPECT_EQ(retried->payload.at("reason"), "PowerUp");
    accept_boot(retried->unique_id);
}

// A BootNotification.req retried after Pending keeps the reason it was sent with at start-up.
TEST_P(ChargePointProfileSwitchTestV2, PendingRetryKeepsStartReason) {
    create_charge_point();
    charge_point->start(BootReasonEnum::RemoteReset, false);
    charge_point->on_websocket_connected(SLOT_1, profile(), GetParam());
    const auto boot = wait_for("BootNotification", 1);
    ASSERT_TRUE(boot.has_value()) << "no BootNotification.req after start";
    EXPECT_EQ(boot->payload.at("reason"), "RemoteReset");
    answer_boot(boot->unique_id, RegistrationStatusEnum::Pending, 1);

    const auto retried = wait_for("BootNotification", 2);
    ASSERT_TRUE(retried.has_value()) << "the BootNotification.req was not retried";
    EXPECT_EQ(retried->payload.at("reason"), "RemoteReset");
    accept_boot(retried->unique_id);
}

// A BootNotification.req requested by TriggerMessage carries reason Triggered, but the retries that follow keep the
// reason of the registration they belong to.
TEST_P(ChargePointProfileSwitchTestV2, TriggeredBootNotificationDoesNotChangeRetryReason) {
    register_on_slot(SLOT_1);

    switch_to_slot(SLOT_1, SLOT_2);
    const auto boot = wait_for("BootNotification", 2);
    ASSERT_TRUE(boot.has_value()) << "no BootNotification.req after switching configuration slot";
    answer_boot(boot->unique_id, RegistrationStatusEnum::Pending, 3600);

    csms_to_charge_point(R"([2, "trigger", "TriggerMessage", {"requestedMessage": "BootNotification"}])");
    const auto triggered = wait_for("BootNotification", 3);
    ASSERT_TRUE(triggered.has_value()) << "TriggerMessage did not send a BootNotification.req";
    EXPECT_EQ(triggered->payload.at("reason"), "Triggered");
    answer_boot(triggered->unique_id, RegistrationStatusEnum::Pending, 1);

    const auto retried = wait_for("BootNotification", 4);
    ASSERT_TRUE(retried.has_value()) << "the BootNotification.req was not retried";
    EXPECT_EQ(retried->payload.at("reason"), "Unknown")
        << "the retry took the reason of the triggered BootNotification.req";
    accept_boot(retried->unique_id);
}

INSTANTIATE_TEST_SUITE_P(OcppVersions, ChargePointProfileSwitchTestV2,
                         ::testing::Values(OcppProtocolVersion::v201, OcppProtocolVersion::v21),
                         [](const ::testing::TestParamInfo<OcppProtocolVersion>& info) {
                             return info.param == OcppProtocolVersion::v201 ? std::string("OCPP201")
                                                                            : std::string("OCPP21");
                         });

} // namespace ocpp::v2
