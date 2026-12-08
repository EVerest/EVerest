// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <ocpp/v2/functional_blocks/smart_charging.hpp>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>

#include <unistd.h>

#include <date/tz.h>
#include <sqlite3.h>

#include <comparators.hpp>
#include <ocpp/common/call_types.hpp>
#include <ocpp/common/types.hpp>
#include <ocpp/v2/ctrlr_component_variables.hpp>
#include <ocpp/v2/database_handler.hpp>
#include <ocpp/v2/device_model.hpp>
#include <ocpp/v2/evse.hpp>
#include <ocpp/v2/functional_blocks/functional_block_context.hpp>
#include <ocpp/v2/ocpp_enums.hpp>
#include <ocpp/v2/ocpp_types.hpp>
#include <ocpp/v21/messages/PullDynamicScheduleUpdate.hpp>
#include <ocpp/v21/messages/UpdateDynamicSchedule.hpp>

#include "component_state_manager_mock.hpp"
#include "connectivity_manager_mock.hpp"
#include "device_model_test_helper.hpp"
#include "evse_manager_fake.hpp"
#include "evse_mock.hpp"
#include "evse_security_mock.hpp"
#include "lib/ocpp/common/database_testing_utils.hpp"
#include "message_dispatcher_mock.hpp"
#include "smart_charging_test_utils.hpp"

using ::testing::_;
using ::testing::ByMove;
using ::testing::Invoke;
using ::testing::MockFunction;
using ::testing::Return;
using ::testing::ReturnRef;

namespace ocpp::v2 {

TEST_F(SmartChargingTestV21,
       K01FR44_IfPhaseToUseProvidedForDCChargingStationAndDCInputPhaseControlFalse_ThenProfileIsInvalid) {
    auto mock_evse = testing::NiceMock<EvseMock>();
    ON_CALL(mock_evse, get_current_phase_type).WillByDefault(testing::Return(CurrentPhaseType::DC));
    ON_CALL(mock_evse, get_id).WillByDefault(testing::Return(1));
    ComponentVariable c =
        EvseComponentVariables::get_component_variable(1, EvseComponentVariables::DCInputPhaseControl);
    device_model->set_value(c.component, c.variable.value(), AttributeEnum::Actual, "false", "test", true);

    auto periods = create_charging_schedule_periods(0, 1, 1, 5.0f);
    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    auto sut = smart_charging.validate_profile_schedules(profile, &mock_evse);

    EXPECT_THAT(sut, testing::Eq(ProfileValidationResultEnum::ChargingSchedulePeriodNoPhaseForDC));
}

TEST_F(SmartChargingTestV21,
       K01FR44_IfPhaseToUseProvidedForDCChargingStationAndDCInputPhaseControlTrue_ThenProfileIsValid) {
    auto mock_evse = testing::NiceMock<EvseMock>();
    ON_CALL(mock_evse, get_current_phase_type).WillByDefault(testing::Return(CurrentPhaseType::DC));
    ON_CALL(mock_evse, get_id).WillByDefault(testing::Return(1));
    ComponentVariable c =
        EvseComponentVariables::get_component_variable(1, EvseComponentVariables::DCInputPhaseControl);
    device_model->set_value(c.component, c.variable.value(), AttributeEnum::Actual, "true", "test", true);

    auto periods = create_charging_schedule_periods(0, 1, 1, 5.0f);
    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    auto sut = smart_charging.validate_profile_schedules(profile, &mock_evse);

    EXPECT_THAT(sut, testing::Eq(ProfileValidationResultEnum::Valid));
}

TEST_F(SmartChargingTestV21, K01FR55_AllChargingProfilesAreStored) {
    // In the default device model, all charging profiles must be set to persistent true, because we don't have a local
    // storage or in-memory storage for the charging profiles (everything is currently stored in the database).
    EXPECT_TRUE(device_model
                    ->get_optional_value<bool>(
                        ControllerComponentVariables::ChargingProfilePersistenceChargingStationExternalConstraints)
                    .value_or(false));
    EXPECT_TRUE(
        device_model->get_optional_value<bool>(ControllerComponentVariables::ChargingProfilePersistenceLocalGeneration)
            .value_or(false));
    EXPECT_TRUE(
        device_model->get_optional_value<bool>(ControllerComponentVariables::ChargingProfilePersistenceTxProfile)
            .value_or(false));
}

TEST_F(SmartChargingTestV21, K01FR56_NewChargingProfileStoredTooQuicklyAfterThePrevious) {
    const ComponentVariable update_rate_limit = ControllerComponentVariables::ChargingProfileUpdateRateLimit;
    device_model->set_value(update_rate_limit.component, update_rate_limit.variable.value(), AttributeEnum::Actual,
                            "5000", "test", true);

    auto periods = create_charging_schedule_periods(0, 1, 1, 0.5f);
    auto existing_profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxDefaultProfile,
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00")), {},
        ChargingProfileKindEnum::Absolute, DEFAULT_STACK_LEVEL, ocpp::DateTime("2024-01-01T13:00:00"),
        ocpp::DateTime("2024-02-01T13:00:00"));

    auto response = smart_charging.conform_validate_and_add_profile(existing_profile, DEFAULT_EVSE_ID);
    EXPECT_THAT(response.status, testing::Eq(ChargingProfileStatusEnum::Accepted));

    response = smart_charging.conform_validate_and_add_profile(existing_profile, DEFAULT_EVSE_ID);
    EXPECT_THAT(response.status, testing::Eq(ChargingProfileStatusEnum::Rejected));
    EXPECT_EQ(response.statusInfo.value().additionalInfo, "ChargingProfileRateLimitExceeded");

    device_model->set_value(update_rate_limit.component, update_rate_limit.variable.value(), AttributeEnum::Actual, "0",
                            "test", true);

    response = smart_charging.conform_validate_and_add_profile(existing_profile, DEFAULT_EVSE_ID);
    EXPECT_THAT(response.status, testing::Eq(ChargingProfileStatusEnum::Accepted));
}

TEST_F(SmartChargingTestV21, ValidationForAddAppliesTheRateLimitAndStoresNothing) {
    const ComponentVariable update_rate_limit = ControllerComponentVariables::ChargingProfileUpdateRateLimit;
    device_model->set_value(update_rate_limit.component, update_rate_limit.variable.value(), AttributeEnum::Actual,
                            "5000", "test", true);

    auto periods = create_charging_schedule_periods(0, 1, 1, 0.5f);
    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxDefaultProfile,
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00")), {},
        ChargingProfileKindEnum::Absolute, DEFAULT_STACK_LEVEL, ocpp::DateTime("2024-01-01T13:00:00"),
        ocpp::DateTime("2024-02-01T13:00:00"));

    EXPECT_EQ(smart_charging.conform_and_validate_profile_for_add(profile, DEFAULT_EVSE_ID),
              ProfileValidationResultEnum::Valid);
    // a validated profile counts for the rate limit even when it is not stored afterwards
    EXPECT_EQ(smart_charging.conform_and_validate_profile_for_add(profile, DEFAULT_EVSE_ID),
              ProfileValidationResultEnum::ChargingProfileRateLimitExceeded);
    EXPECT_TRUE(database_handler->get_all_charging_profiles().empty());

    device_model->set_value(update_rate_limit.component, update_rate_limit.variable.value(), AttributeEnum::Actual, "0",
                            "test", true);
}

TEST_F(SmartChargingTestV21, K01FR70_PriorityChargingCanNotHaveValueForDuration) {
    const ComponentVariable supported_additional_purpose = ControllerComponentVariables::SupportedAdditionalPurposes;
    device_model->set_value(supported_additional_purpose.component, supported_additional_purpose.variable.value(),
                            AttributeEnum::Actual, "PriorityCharging", "test", true);
    auto periods = create_charging_schedule_periods(0, 1, 1, 0.5f);
    auto existing_profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::PriorityCharging,
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00"), 5000), {},
        ChargingProfileKindEnum::Absolute, DEFAULT_STACK_LEVEL, ocpp::DateTime("2024-01-01T13:00:00"),
        ocpp::DateTime("2024-02-01T13:00:00"));

    auto response = smart_charging.conform_validate_and_add_profile(existing_profile, DEFAULT_EVSE_ID);
    EXPECT_THAT(response.status, testing::Eq(ChargingProfileStatusEnum::Rejected));
    EXPECT_EQ(response.statusInfo.value().reasonCode, "InvalidSchedule");
    EXPECT_EQ(response.statusInfo.value().additionalInfo, "ChargingSchedulePriorityExtranousDuration");
}

TEST_F(SmartChargingTestV21, K01FR71_PriorityChargingMustHaveOperationModeChargingOnly_Rejected) {
    const ComponentVariable supported_additional_purpose = ControllerComponentVariables::SupportedAdditionalPurposes;
    device_model->set_value(supported_additional_purpose.component, supported_additional_purpose.variable.value(),
                            AttributeEnum::Actual, "PriorityCharging", "test", true);
    auto periods = create_charging_schedule_periods(0, 1, 1, 0.5f);
    ASSERT_GE(periods.size(), 1);
    periods.at(0).operationMode = OperationModeEnum::ExternalLimits;
    auto existing_profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::PriorityCharging,
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00")), {},
        ChargingProfileKindEnum::Absolute, DEFAULT_STACK_LEVEL, ocpp::DateTime("2024-01-01T13:00:00"),
        ocpp::DateTime("2024-02-01T13:00:00"));

    auto response = smart_charging.conform_validate_and_add_profile(existing_profile, DEFAULT_EVSE_ID);
    EXPECT_THAT(response.status, testing::Eq(ChargingProfileStatusEnum::Rejected));
    EXPECT_EQ(response.statusInfo.value().reasonCode, "InvalidSchedule");
    EXPECT_EQ(response.statusInfo.value().additionalInfo, "ChargingSchedulePeriodPriorityChargingNotChargingOnly");
}

TEST_F(SmartChargingTestV21, K01FR71_PriorityChargingMustHaveOperationModeChargingOnly_Accepted) {
    const ComponentVariable supported_additional_purpose = ControllerComponentVariables::SupportedAdditionalPurposes;
    device_model->set_value(supported_additional_purpose.component, supported_additional_purpose.variable.value(),
                            AttributeEnum::Actual, "PriorityCharging", "test", true);
    auto periods = create_charging_schedule_periods(0, 1, 1, 0.5f);
    ASSERT_GE(periods.size(), 1);
    periods.at(0).operationMode = OperationModeEnum::ChargingOnly;
    auto existing_profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::PriorityCharging,
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00")), {},
        ChargingProfileKindEnum::Absolute, DEFAULT_STACK_LEVEL, ocpp::DateTime("2024-01-01T13:00:00"),
        ocpp::DateTime("2024-02-01T13:00:00"));

    auto response = smart_charging.conform_validate_and_add_profile(existing_profile, DEFAULT_EVSE_ID);
    EXPECT_THAT(response.status, testing::Eq(ChargingProfileStatusEnum::Accepted));
}

TEST_F(SmartChargingTestV21, K01FR81_ChargingProfileIdIsBiggerThanMaxExternalConstraintsId_Rejected) {
    const ComponentVariable max_external_constraints_id = ControllerComponentVariables::MaxExternalConstraintsId;
    device_model->set_value(max_external_constraints_id.component, max_external_constraints_id.variable.value(),
                            AttributeEnum::Actual, "25", "test", true);
    auto periods = create_charging_schedule_periods(0, 1, 1, 0.5f);
    auto existing_profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxDefaultProfile,
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00")), {},
        ChargingProfileKindEnum::Absolute, DEFAULT_STACK_LEVEL, ocpp::DateTime("2024-01-01T13:00:00"),
        ocpp::DateTime("2024-02-01T13:00:00"));

    auto response = smart_charging.conform_validate_and_add_profile(existing_profile, DEFAULT_EVSE_ID);
    EXPECT_THAT(response.status, testing::Eq(ChargingProfileStatusEnum::Rejected));
    EXPECT_EQ(response.statusInfo.value().reasonCode, "InvalidProfileId");
    EXPECT_EQ(response.statusInfo.value().additionalInfo, "ChargingProfileIdSmallerThanMaxExternalConstraintsId");
}

TEST_F(SmartChargingTestV21, K01FR81_ChargingProfileIdIsBiggerThanMaxExternalConstraintsId_Accepted) {
    const ComponentVariable max_external_constraints_id = ControllerComponentVariables::MaxExternalConstraintsId;
    device_model->set_value(max_external_constraints_id.component, max_external_constraints_id.variable.value(),
                            AttributeEnum::Actual, "25", "test", true);
    auto periods = create_charging_schedule_periods(0, 1, 1, 0.5f);
    auto existing_profile = create_charging_profile(
        26, ChargingProfilePurposeEnum::TxDefaultProfile,
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00")), {},
        ChargingProfileKindEnum::Absolute, DEFAULT_STACK_LEVEL, ocpp::DateTime("2024-01-01T13:00:00"),
        ocpp::DateTime("2024-02-01T13:00:00"));

    auto response = smart_charging.conform_validate_and_add_profile(existing_profile, DEFAULT_EVSE_ID);
    EXPECT_THAT(response.status, testing::Eq(ChargingProfileStatusEnum::Accepted));
}

TEST_F(SmartChargingTestV21, K01FR120_PriorityChargingNotSupported) {
    const ComponentVariable supported_additional_purpose = ControllerComponentVariables::SupportedAdditionalPurposes;
    device_model->set_value(supported_additional_purpose.component, supported_additional_purpose.variable.value(),
                            AttributeEnum::Actual, "", "test", true);
    auto periods = create_charging_schedule_periods(0, 1, 1, 0.5f);
    ASSERT_GE(periods.size(), 1);
    periods.at(0).operationMode = OperationModeEnum::ChargingOnly;
    auto existing_profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::PriorityCharging,
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00")), {},
        ChargingProfileKindEnum::Absolute, DEFAULT_STACK_LEVEL, ocpp::DateTime("2024-01-01T13:00:00"),
        ocpp::DateTime("2024-02-01T13:00:00"));

    auto response = smart_charging.conform_validate_and_add_profile(existing_profile, DEFAULT_EVSE_ID);
    EXPECT_THAT(response.status, testing::Eq(ChargingProfileStatusEnum::Rejected));
    EXPECT_EQ(response.statusInfo.value().reasonCode, "UnsupportedPurpose");
    EXPECT_EQ(response.statusInfo.value().additionalInfo, "ChargingProfileUnsupportedPurpose");
}

TEST_F(SmartChargingTestV21, K01FR120_LocalGenerationNotSupported) {
    const ComponentVariable supported_additional_purpose = ControllerComponentVariables::SupportedAdditionalPurposes;
    device_model->set_value(supported_additional_purpose.component, supported_additional_purpose.variable.value(),
                            AttributeEnum::Actual, "", "test", true);
    auto periods = create_charging_schedule_periods(0, 1, 1, 0.5f);
    ASSERT_GE(periods.size(), 1);
    auto existing_profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::LocalGeneration,
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00")), {},
        ChargingProfileKindEnum::Absolute, DEFAULT_STACK_LEVEL, ocpp::DateTime("2024-01-01T13:00:00"),
        ocpp::DateTime("2024-02-01T13:00:00"));

    auto response = smart_charging.conform_validate_and_add_profile(existing_profile, DEFAULT_EVSE_ID);
    EXPECT_THAT(response.status, testing::Eq(ChargingProfileStatusEnum::Rejected));
    EXPECT_EQ(response.statusInfo.value().reasonCode, "UnsupportedPurpose");
    EXPECT_EQ(response.statusInfo.value().additionalInfo, "ChargingProfileUnsupportedPurpose");
}

TEST_F(SmartChargingTestV21, K01FR121_DynamicProfilesNotSupported) {
    const ComponentVariable supports_dynamic_profiles = ControllerComponentVariables::SupportsDynamicProfiles;
    device_model->set_value(supports_dynamic_profiles.component, supports_dynamic_profiles.variable.value(),
                            AttributeEnum::Actual, "false", "test", true);
    auto periods = create_charging_schedule_periods(0, 1, 1, 0.5f);
    ASSERT_GE(periods.size(), 1);
    auto existing_profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxDefaultProfile,
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00")), {},
        ChargingProfileKindEnum::Dynamic, DEFAULT_STACK_LEVEL, ocpp::DateTime("2024-01-01T13:00:00"),
        ocpp::DateTime("2024-02-01T13:00:00"));

    auto response = smart_charging.conform_validate_and_add_profile(existing_profile, DEFAULT_EVSE_ID);
    EXPECT_THAT(response.status, testing::Eq(ChargingProfileStatusEnum::Rejected));
    EXPECT_EQ(response.statusInfo.value().reasonCode, "UnsupportedKind");
    EXPECT_EQ(response.statusInfo.value().additionalInfo, "ChargingProfileUnsupportedKind");
}

TEST_F(SmartChargingTestV21, K01FR122_DynUpdateIntervalSetWhileProfileIsNotDynamic) {
    const ComponentVariable supports_dynamic_profiles = ControllerComponentVariables::SupportsDynamicProfiles;
    device_model->set_value(supports_dynamic_profiles.component, supports_dynamic_profiles.variable.value(),
                            AttributeEnum::Actual, "true", "test", true);
    auto periods = create_charging_schedule_periods(0, 1, 1, 0.5f);
    ASSERT_GE(periods.size(), 1);
    auto existing_profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxDefaultProfile,
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00")), {},
        ChargingProfileKindEnum::Absolute, DEFAULT_STACK_LEVEL, ocpp::DateTime("2024-01-01T13:00:00"),
        ocpp::DateTime("2024-02-01T13:00:00"));
    existing_profile.dynUpdateInterval = 20;

    auto response = smart_charging.conform_validate_and_add_profile(existing_profile, DEFAULT_EVSE_ID);
    EXPECT_THAT(response.status, testing::Eq(ChargingProfileStatusEnum::Rejected));
    EXPECT_EQ(response.statusInfo.value().reasonCode, "InvalidProfile");
    EXPECT_EQ(response.statusInfo.value().additionalInfo, "ChargingProfileNotDynamic");
}

TEST_F(SmartChargingTestV21, K01FR123_LocalTimeNotSupported) {
    // Local time is default not supported, so we don't set the value in the device model here.
    auto periods = create_charging_schedule_periods(0, 1, 1, 0.5f);
    ASSERT_GE(periods.size(), 1);
    auto charging_schedule =
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00"));
    charging_schedule.useLocalTime = true;
    auto existing_profile =
        create_charging_profile(DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxDefaultProfile, charging_schedule, {},
                                ChargingProfileKindEnum::Absolute, DEFAULT_STACK_LEVEL,
                                ocpp::DateTime("2024-01-01T13:00:00"), ocpp::DateTime("2024-02-01T13:00:00"));

    auto response = smart_charging.conform_validate_and_add_profile(existing_profile, DEFAULT_EVSE_ID);
    EXPECT_THAT(response.status, testing::Eq(ChargingProfileStatusEnum::Rejected));
    EXPECT_EQ(response.statusInfo.value().reasonCode, "InvalidSchedule");
    EXPECT_EQ(response.statusInfo.value().additionalInfo, "ChargingScheduleUnsupportedLocalTime");
}

TEST_F(SmartChargingTestV21, K01FR124_RandomizedDelayNotSupported) {
    // Randomized Delay is default not supported, so we don't set the value in the device model here.
    auto periods = create_charging_schedule_periods(0, 1, 1, 0.5f);
    ASSERT_GE(periods.size(), 1);
    auto charging_schedule =
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00"));
    charging_schedule.randomizedDelay = 10;
    auto existing_profile =
        create_charging_profile(DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxDefaultProfile, charging_schedule, {},
                                ChargingProfileKindEnum::Absolute, DEFAULT_STACK_LEVEL,
                                ocpp::DateTime("2024-01-01T13:00:00"), ocpp::DateTime("2024-02-01T13:00:00"));

    auto response = smart_charging.conform_validate_and_add_profile(existing_profile, DEFAULT_EVSE_ID);
    EXPECT_THAT(response.status, testing::Eq(ChargingProfileStatusEnum::Rejected));
    EXPECT_EQ(response.statusInfo.value().reasonCode, "InvalidSchedule");
    EXPECT_EQ(response.statusInfo.value().additionalInfo, "ChargingScheduleUnsupportedRandomizedDelay");
}

TEST_F(SmartChargingTestV21, K01FR125_LimitAtSoCNotSupported) {
    // LimitAtSoc is default not supported, so we don't set the value in the device model here.
    auto periods = create_charging_schedule_periods(0, 1, 1, 0.5f);
    ASSERT_GE(periods.size(), 1);
    auto charging_schedule =
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00"));
    charging_schedule.limitAtSoC = {1, 22.0f, std::nullopt};
    auto existing_profile =
        create_charging_profile(DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxDefaultProfile, charging_schedule, {},
                                ChargingProfileKindEnum::Absolute, DEFAULT_STACK_LEVEL,
                                ocpp::DateTime("2024-01-01T13:00:00"), ocpp::DateTime("2024-02-01T13:00:00"));

    auto response = smart_charging.conform_validate_and_add_profile(existing_profile, DEFAULT_EVSE_ID);
    EXPECT_THAT(response.status, testing::Eq(ChargingProfileStatusEnum::Rejected));
    EXPECT_EQ(response.statusInfo.value().reasonCode, "InvalidSchedule");
    EXPECT_EQ(response.statusInfo.value().additionalInfo, "ChargingScheduleUnsupportedLimitAtSoC");
}

TEST_F(SmartChargingTestV21, K01FR126_EvseSleepNotSupported) {
    // K01.FR.126: evseSleep is only valid with operationMode Idle; default operationMode is ChargingOnly.
    auto periods = create_charging_schedule_periods(0, 1, 1, 0.5f);
    ASSERT_GE(periods.size(), 1);
    periods.at(0).evseSleep = true;
    auto charging_schedule =
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00"));
    auto existing_profile =
        create_charging_profile(DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxDefaultProfile, charging_schedule, {},
                                ChargingProfileKindEnum::Absolute, DEFAULT_STACK_LEVEL,
                                ocpp::DateTime("2024-01-01T13:00:00"), ocpp::DateTime("2024-02-01T13:00:00"));

    auto response = smart_charging.conform_validate_and_add_profile(existing_profile, DEFAULT_EVSE_ID);
    EXPECT_THAT(response.status, testing::Eq(ChargingProfileStatusEnum::Rejected));
    EXPECT_EQ(response.statusInfo.value().reasonCode, "InvalidSchedule");
    EXPECT_EQ(response.statusInfo.value().additionalInfo, "ChargingScheduleUnsupportedEvseSleep");
}

TEST_F(SmartChargingTestV21, Q10FR05_IdleEvseSleepUnsupported_NotRejected) {
    // Q10 error handling / Q10.FR.05: when EvseSleep is unsupported, the flag must be ignored (accept, not reject).
    auto mock_evse = testing::NiceMock<EvseMock>();
    ON_CALL(mock_evse, get_id).WillByDefault(testing::Return(1));

    auto periods = create_charging_schedule_periods({0});
    ASSERT_GE(periods.size(), 1);
    periods.at(0).operationMode = OperationModeEnum::Idle;
    periods.at(0).evseSleep = true;
    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    auto sut = smart_charging.validate_profile_schedules(profile, &mock_evse);

    EXPECT_NE(sut, ProfileValidationResultEnum::ChargingScheduleUnsupportedEvseSleep);
}

TEST_F(SmartChargingTestV21, K01FR126_EvseSleepNonIdle_RejectedEvenWhenSupported) {
    // K01.FR.126: non-Idle + evseSleep=true must reject even when SupportsEvseSleep=true.
    auto mock_evse = testing::NiceMock<EvseMock>();
    ON_CALL(mock_evse, get_id).WillByDefault(testing::Return(1));

    const auto& cv = ControllerComponentVariables::SupportsEvseSleep;
    device_model->set_value(cv.component, cv.variable.value(), AttributeEnum::Actual, "true", "test", true);

    auto periods = create_charging_schedule_periods(0, 1, 1, 0.5f);
    ASSERT_GE(periods.size(), 1);
    periods.at(0).operationMode = OperationModeEnum::ChargingOnly;
    periods.at(0).evseSleep = true;
    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    auto sut = smart_charging.validate_profile_schedules(profile, &mock_evse);

    EXPECT_EQ(sut, ProfileValidationResultEnum::ChargingScheduleUnsupportedEvseSleep);
}

// Test for Table 95. operationMode for various ChargingProfilePurposes
class OperationModesForChargingProfileV21_Param_Test
    : public ::testing::WithParamInterface<std::tuple<ChargingProfilePurposeEnum, OperationModeEnum, bool>>,
      public SmartChargingTestV21 {};

INSTANTIATE_TEST_SUITE_P(
    OperationModesForChargingProfile_Instantiate, OperationModesForChargingProfileV21_Param_Test,
    testing::Values(
        std::make_tuple(ChargingProfilePurposeEnum::TxProfile, OperationModeEnum::ChargingOnly, true),
        std::make_tuple(ChargingProfilePurposeEnum::TxProfile, OperationModeEnum::ExternalSetpoint, true),
        std::make_tuple(ChargingProfilePurposeEnum::TxProfile, OperationModeEnum::ExternalLimits, true),
        std::make_tuple(ChargingProfilePurposeEnum::TxProfile, OperationModeEnum::CentralFrequency, true),
        std::make_tuple(ChargingProfilePurposeEnum::TxProfile, OperationModeEnum::LocalFrequency, true),
        std::make_tuple(ChargingProfilePurposeEnum::TxProfile, OperationModeEnum::LocalLoadBalancing, true),
        std::make_tuple(ChargingProfilePurposeEnum::TxProfile, OperationModeEnum::Idle, true),
        std::make_tuple(ChargingProfilePurposeEnum::TxDefaultProfile, OperationModeEnum::ChargingOnly, true),
        std::make_tuple(ChargingProfilePurposeEnum::TxDefaultProfile, OperationModeEnum::ExternalSetpoint, true),
        std::make_tuple(ChargingProfilePurposeEnum::TxDefaultProfile, OperationModeEnum::ExternalLimits, true),
        std::make_tuple(ChargingProfilePurposeEnum::TxDefaultProfile, OperationModeEnum::CentralFrequency, true),
        std::make_tuple(ChargingProfilePurposeEnum::TxDefaultProfile, OperationModeEnum::LocalFrequency, true),
        std::make_tuple(ChargingProfilePurposeEnum::TxDefaultProfile, OperationModeEnum::LocalLoadBalancing, true),
        std::make_tuple(ChargingProfilePurposeEnum::TxDefaultProfile, OperationModeEnum::Idle, true),
        std::make_tuple(ChargingProfilePurposeEnum::PriorityCharging, OperationModeEnum::ChargingOnly, true),
        std::make_tuple(ChargingProfilePurposeEnum::PriorityCharging, OperationModeEnum::ExternalSetpoint, false),
        std::make_tuple(ChargingProfilePurposeEnum::PriorityCharging, OperationModeEnum::ExternalLimits, false),
        std::make_tuple(ChargingProfilePurposeEnum::PriorityCharging, OperationModeEnum::CentralFrequency, false),
        std::make_tuple(ChargingProfilePurposeEnum::PriorityCharging, OperationModeEnum::LocalFrequency, false),
        std::make_tuple(ChargingProfilePurposeEnum::PriorityCharging, OperationModeEnum::LocalLoadBalancing, false),
        std::make_tuple(ChargingProfilePurposeEnum::PriorityCharging, OperationModeEnum::Idle, false),
        std::make_tuple(ChargingProfilePurposeEnum::ChargingStationMaxProfile, OperationModeEnum::ChargingOnly, true),
        std::make_tuple(ChargingProfilePurposeEnum::ChargingStationMaxProfile, OperationModeEnum::ExternalSetpoint,
                        false),
        std::make_tuple(ChargingProfilePurposeEnum::ChargingStationMaxProfile, OperationModeEnum::ExternalLimits,
                        false),
        std::make_tuple(ChargingProfilePurposeEnum::ChargingStationMaxProfile, OperationModeEnum::CentralFrequency,
                        false),
        std::make_tuple(ChargingProfilePurposeEnum::ChargingStationMaxProfile, OperationModeEnum::LocalFrequency,
                        false),
        std::make_tuple(ChargingProfilePurposeEnum::ChargingStationMaxProfile, OperationModeEnum::LocalLoadBalancing,
                        false),
        std::make_tuple(ChargingProfilePurposeEnum::ChargingStationMaxProfile, OperationModeEnum::Idle, false),
        std::make_tuple(ChargingProfilePurposeEnum::ChargingStationExternalConstraints, OperationModeEnum::ChargingOnly,
                        true),
        std::make_tuple(ChargingProfilePurposeEnum::ChargingStationExternalConstraints,
                        OperationModeEnum::ExternalSetpoint, true),
        std::make_tuple(ChargingProfilePurposeEnum::ChargingStationExternalConstraints,
                        OperationModeEnum::ExternalLimits, true),
        std::make_tuple(ChargingProfilePurposeEnum::ChargingStationExternalConstraints,
                        OperationModeEnum::CentralFrequency, false),
        std::make_tuple(ChargingProfilePurposeEnum::ChargingStationExternalConstraints,
                        OperationModeEnum::LocalFrequency, false),
        std::make_tuple(ChargingProfilePurposeEnum::ChargingStationExternalConstraints,
                        OperationModeEnum::LocalLoadBalancing, false),
        std::make_tuple(ChargingProfilePurposeEnum::ChargingStationExternalConstraints, OperationModeEnum::Idle, false),
        std::make_tuple(ChargingProfilePurposeEnum::LocalGeneration, OperationModeEnum::ChargingOnly, true),
        std::make_tuple(ChargingProfilePurposeEnum::LocalGeneration, OperationModeEnum::ExternalSetpoint, false),
        std::make_tuple(ChargingProfilePurposeEnum::LocalGeneration, OperationModeEnum::ExternalLimits, true),
        std::make_tuple(ChargingProfilePurposeEnum::LocalGeneration, OperationModeEnum::CentralFrequency, false),
        std::make_tuple(ChargingProfilePurposeEnum::LocalGeneration, OperationModeEnum::LocalFrequency, false),
        std::make_tuple(ChargingProfilePurposeEnum::LocalGeneration, OperationModeEnum::LocalLoadBalancing, false),
        std::make_tuple(ChargingProfilePurposeEnum::LocalGeneration, OperationModeEnum::Idle, false)));

TEST_P(OperationModesForChargingProfileV21_Param_Test, SupportedOperationModesForChargingProfile) {
    auto mock_evse = testing::NiceMock<EvseMock>();
    const ComponentVariable supported_additional_purpose = ControllerComponentVariables::SupportedAdditionalPurposes;
    device_model->set_value(supported_additional_purpose.component, supported_additional_purpose.variable.value(),
                            AttributeEnum::Actual, "PriorityCharging,LocalGeneration", "test", true);
    ON_CALL(mock_evse, get_id).WillByDefault(testing::Return(1));

    auto periods = create_charging_schedule_periods(0, 1, 1, 0.5f);
    ASSERT_GE(periods.size(), 1);
    periods.at(0).operationMode = std::get<1>(GetParam());
    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, std::get<0>(GetParam()),
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")),
        (std::get<0>(GetParam()) == ChargingProfilePurposeEnum::TxProfile ? std::optional<std::string>{DEFAULT_TX_ID}
                                                                          : std::nullopt));

    auto sut = smart_charging.validate_profile_schedules(profile, &mock_evse);

    if (std::get<2>(GetParam())) {
        // We can not make a valid profile for each of the purposes and operation modes, so we only check if the
        // validation result is something else than an unsupported operation mode.
        EXPECT_NE(sut, ProfileValidationResultEnum::ChargingSchedulePeriodUnsupportedOperationMode);
    } else {
        if (std::get<0>(GetParam()) == ChargingProfilePurposeEnum::PriorityCharging) {
            EXPECT_EQ(sut, ProfileValidationResultEnum::ChargingSchedulePeriodPriorityChargingNotChargingOnly);
        } else {
            EXPECT_EQ(sut, ProfileValidationResultEnum::ChargingSchedulePeriodUnsupportedOperationMode);
        }
    }
}

struct LimitAndSetpointsForOperatonModeV21 {
    OperationModeEnum operation_mode;
    bool set_limit;
    bool set_discharge_limit;
    bool set_setpoint;
    bool set_setpoint_reactive;
    bool valid;
};

// Test for Table 95. operationMode for various ChargingProfilePurposes
class LimitsAndSetpointsForOperationModeV21_Param_Test
    : public ::testing::WithParamInterface<std::tuple<OperationModeEnum, bool, bool, bool, bool, bool>>,
      public SmartChargingTestV21 {};

INSTANTIATE_TEST_SUITE_P(
    LimitsAndSetpointsForOperationModeV21_Instantiate, LimitsAndSetpointsForOperationModeV21_Param_Test,
    testing::Values(std::make_tuple(OperationModeEnum::ChargingOnly, true, true, true, true, false),
                    std::make_tuple(OperationModeEnum::ChargingOnly, true, false, false, false, true),
                    std::make_tuple(OperationModeEnum::ChargingOnly, true, false, true, false, false),
                    std::make_tuple(OperationModeEnum::ChargingOnly, false, false, false, false, false),
                    std::make_tuple(OperationModeEnum::CentralSetpoint, true, true, true, true, true),
                    std::make_tuple(OperationModeEnum::CentralSetpoint, true, false, false, false, false),
                    std::make_tuple(OperationModeEnum::CentralSetpoint, true, false, true, false, true),
                    std::make_tuple(OperationModeEnum::CentralSetpoint, false, false, false, false, false),
                    std::make_tuple(OperationModeEnum::CentralSetpoint, false, false, true, false, true),
                    std::make_tuple(OperationModeEnum::CentralFrequency, true, true, true, true, false),
                    std::make_tuple(OperationModeEnum::CentralFrequency, true, false, false, false, false),
                    std::make_tuple(OperationModeEnum::CentralFrequency, true, false, true, false, true),
                    std::make_tuple(OperationModeEnum::CentralFrequency, false, false, false, false, false),
                    std::make_tuple(OperationModeEnum::CentralFrequency, false, false, true, false, true),
                    std::make_tuple(OperationModeEnum::LocalFrequency, true, true, true, true, false),
                    std::make_tuple(OperationModeEnum::LocalFrequency, true, false, false, false, false),
                    std::make_tuple(OperationModeEnum::LocalFrequency, true, false, true, false, false),
                    std::make_tuple(OperationModeEnum::LocalFrequency, false, false, false, false, true),
                    std::make_tuple(OperationModeEnum::LocalFrequency, false, false, true, false, false),
                    std::make_tuple(OperationModeEnum::ExternalSetpoint, true, true, true, true, false),
                    std::make_tuple(OperationModeEnum::ExternalSetpoint, true, false, false, false, true),
                    std::make_tuple(OperationModeEnum::ExternalSetpoint, true, false, true, false, false),
                    std::make_tuple(OperationModeEnum::ExternalSetpoint, false, false, false, false, true),
                    std::make_tuple(OperationModeEnum::ExternalSetpoint, false, false, true, false, false),
                    std::make_tuple(OperationModeEnum::ExternalLimits, true, true, true, true, false),
                    std::make_tuple(OperationModeEnum::ExternalLimits, true, false, false, false, false),
                    std::make_tuple(OperationModeEnum::ExternalLimits, true, false, true, false, false),
                    std::make_tuple(OperationModeEnum::ExternalLimits, false, false, false, false, true),
                    std::make_tuple(OperationModeEnum::ExternalLimits, false, false, true, false, false),
                    std::make_tuple(OperationModeEnum::LocalLoadBalancing, true, true, true, true, false),
                    std::make_tuple(OperationModeEnum::LocalLoadBalancing, true, false, false, false, false),
                    std::make_tuple(OperationModeEnum::LocalLoadBalancing, true, false, true, false, false),
                    std::make_tuple(OperationModeEnum::LocalLoadBalancing, false, false, false, false, true),
                    std::make_tuple(OperationModeEnum::LocalLoadBalancing, false, false, true, false, false)));

TEST_P(LimitsAndSetpointsForOperationModeV21_Param_Test, Q08FR04_LimitsAndSetpoints) {
    LimitAndSetpointsForOperatonModeV21 test_data = {std::get<0>(GetParam()), std::get<1>(GetParam()),
                                                     std::get<2>(GetParam()), std::get<3>(GetParam()),
                                                     std::get<4>(GetParam()), std::get<5>(GetParam())};
    const ComponentVariable supported_additional_purpose = ControllerComponentVariables::SupportedAdditionalPurposes;
    device_model->set_value(supported_additional_purpose.component, supported_additional_purpose.variable.value(),
                            AttributeEnum::Actual, "PriorityCharging,LocalGeneration", "test", true);
    auto mock_evse = testing::NiceMock<EvseMock>();
    ON_CALL(mock_evse, get_id).WillByDefault(testing::Return(1));
    auto periods = create_charging_schedule_periods(0, 1, 1);
    ASSERT_GE(periods.size(), 1);
    auto& period = periods.at(0);
    period.operationMode = test_data.operation_mode;

    if (test_data.set_limit) {
        period.limit = 0.6f;
    }

    if (test_data.set_discharge_limit) {
        period.dischargeLimit = -3.3f;
    }

    if (test_data.set_setpoint) {
        period.setpoint = 4.2f;
    }

    if (test_data.set_setpoint_reactive) {
        period.setpointReactive = 2.2f;
    }

    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxDefaultProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")), {});

    auto sut = smart_charging.validate_profile_schedules(profile, &mock_evse);

    if (test_data.valid) {
        EXPECT_NE(sut, ProfileValidationResultEnum::ChargingSchedulePeriodUnsupportedLimitSetpoint);
    } else {
        EXPECT_EQ(sut, ProfileValidationResultEnum::ChargingSchedulePeriodUnsupportedLimitSetpoint);
    }
}

TEST_F(SmartChargingTestV21, Q09FR01_LocalLoadBalancingNotInSupportedOperationModes_RejectedUnsupportedParam) {
    auto mock_evse = testing::NiceMock<EvseMock>();
    ON_CALL(mock_evse, get_id).WillByDefault(testing::Return(1));
    const auto cv = V2xComponentVariables::get_component_variable(1, V2xComponentVariables::SupportedOperationModes);
    device_model->set_value(cv.component, cv.variable.value(), AttributeEnum::Actual, "ChargingOnly,Idle", "test",
                            true);

    auto periods = create_charging_schedule_periods(0, 1, 1);
    ASSERT_GE(periods.size(), 1);
    periods.at(0).operationMode = OperationModeEnum::LocalLoadBalancing;
    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    auto sut = smart_charging.validate_profile_schedules(profile, &mock_evse);

    EXPECT_THAT(sut, testing::Eq(ProfileValidationResultEnum::ChargingSchedulePeriodLocalLoadBalancingNotSupported));
    EXPECT_EQ(conversions::profile_validation_result_to_reason_code(sut), "UnsupportedParam");
}

TEST_F(SmartChargingTestV21, K01FR115_OperationModeNotInSupportedOperationModes_RejectedInvalidOperationMode) {
    auto mock_evse = testing::NiceMock<EvseMock>();
    ON_CALL(mock_evse, get_id).WillByDefault(testing::Return(1));
    const auto cv = V2xComponentVariables::get_component_variable(1, V2xComponentVariables::SupportedOperationModes);
    device_model->set_value(cv.component, cv.variable.value(), AttributeEnum::Actual, "ChargingOnly,Idle", "test",
                            true);

    auto periods = create_charging_schedule_periods(0, 1, 1);
    ASSERT_GE(periods.size(), 1);
    periods.at(0).operationMode = OperationModeEnum::CentralSetpoint;
    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    auto sut = smart_charging.validate_profile_schedules(profile, &mock_evse);

    EXPECT_THAT(sut, testing::Eq(ProfileValidationResultEnum::ChargingSchedulePeriodOperationModeNotInSupportedList));
    EXPECT_EQ(conversions::profile_validation_result_to_reason_code(sut), "InvalidOperationMode");
}

TEST_F(SmartChargingTestV21, K01FR115_OperationModeInSupportedOperationModes_NotRejected) {
    auto mock_evse = testing::NiceMock<EvseMock>();
    ON_CALL(mock_evse, get_id).WillByDefault(testing::Return(1));
    const auto cv = V2xComponentVariables::get_component_variable(1, V2xComponentVariables::SupportedOperationModes);
    device_model->set_value(cv.component, cv.variable.value(), AttributeEnum::Actual, "ChargingOnly,Idle", "test",
                            true);

    auto periods = create_charging_schedule_periods(0, 1, 1);
    ASSERT_GE(periods.size(), 1);
    periods.at(0).operationMode = OperationModeEnum::Idle;
    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    auto sut = smart_charging.validate_profile_schedules(profile, &mock_evse);

    EXPECT_NE(sut, ProfileValidationResultEnum::ChargingSchedulePeriodLocalLoadBalancingNotSupported);
    EXPECT_NE(sut, ProfileValidationResultEnum::ChargingSchedulePeriodOperationModeNotInSupportedList);
}

TEST_F(SmartChargingTestV21, Q08FR02_LocalFrequency_ChargingRateUnitW_NoFreqWattCurve) {
    auto mock_evse = testing::NiceMock<EvseMock>();
    ON_CALL(mock_evse, get_id).WillByDefault(testing::Return(1));

    auto periods = create_charging_schedule_periods(0, 1, 1);
    ASSERT_GE(periods.size(), 1);
    periods.at(0).operationMode = OperationModeEnum::LocalFrequency;
    periods.at(0).v2xBaseline = 6.6f;
    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    auto sut = smart_charging.validate_profile_schedules(profile, &mock_evse);

    EXPECT_THAT(sut, testing::Eq(ProfileValidationResultEnum::ChargingSchedulePeriodNoFreqWattCurve));
}

TEST_F(SmartChargingTestV21, Q08FR02_LocalFrequency_ChargingRateUnitW_TooSmallFreqWattCurve) {
    auto mock_evse = testing::NiceMock<EvseMock>();
    ON_CALL(mock_evse, get_id).WillByDefault(testing::Return(1));

    auto periods = create_charging_schedule_periods(0, 1, 1);
    ASSERT_GE(periods.size(), 1);
    periods.at(0).operationMode = OperationModeEnum::LocalFrequency;
    periods.at(0).v2xFreqWattCurve = {{0.2f, 1.0f, std::nullopt}};
    periods.at(0).v2xBaseline = 6.6f;
    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    auto sut = smart_charging.validate_profile_schedules(profile, &mock_evse);

    EXPECT_THAT(sut, testing::Eq(ProfileValidationResultEnum::ChargingSchedulePeriodNoFreqWattCurve));
}

TEST_F(SmartChargingTestV21, Q08FR02_LocalFrequency_ChargingRateUnitW_NoV2xBaseLine) {
    auto mock_evse = testing::NiceMock<EvseMock>();
    ON_CALL(mock_evse, get_id).WillByDefault(testing::Return(1));

    auto periods = create_charging_schedule_periods(0, 1, 1);
    ASSERT_GE(periods.size(), 1);
    periods.at(0).operationMode = OperationModeEnum::LocalFrequency;
    periods.at(0).v2xFreqWattCurve = {{0.2f, 1.0f, std::nullopt}, {3.4f, 4.2f, std::nullopt}};
    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    auto sut = smart_charging.validate_profile_schedules(profile, &mock_evse);

    EXPECT_THAT(sut, testing::Eq(ProfileValidationResultEnum::ChargingSchedulePeriodNoFreqWattCurve));
}

TEST_F(SmartChargingTestV21, Q08FR05_LocalFrequency_ChargingRateUnitA_Invalid) {
    auto mock_evse = testing::NiceMock<EvseMock>();
    ON_CALL(mock_evse, get_id).WillByDefault(testing::Return(1));

    auto periods = create_charging_schedule_periods(0, 1, 1, 5.0f);
    ASSERT_GE(periods.size(), 1);
    periods.at(0).operationMode = OperationModeEnum::LocalFrequency;
    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    auto sut = smart_charging.validate_profile_schedules(profile, &mock_evse);

    EXPECT_THAT(sut, testing::Eq(ProfileValidationResultEnum::ChargingScheduleChargingRateUnitUnsupported));
}

TEST_F(SmartChargingTestV21, Q08FR05_LocalFrequency_ChargingRateUnitW_Valid) {
    auto mock_evse = testing::NiceMock<EvseMock>();
    ON_CALL(mock_evse, get_id).WillByDefault(testing::Return(1));

    auto periods = create_charging_schedule_periods(0, 1, 1);
    ASSERT_GE(periods.size(), 1);
    periods.at(0).operationMode = OperationModeEnum::LocalFrequency;
    periods.at(0).v2xFreqWattCurve = {{0.2f, 1.0f, std::nullopt}, {3.4f, 4.2f, std::nullopt}};
    periods.at(0).v2xBaseline = 6.6f;
    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    auto sut = smart_charging.validate_profile_schedules(profile, &mock_evse);

    EXPECT_THAT(sut, testing::Eq(ProfileValidationResultEnum::Valid));
}

TEST_F(SmartChargingTestV21, AllSetpointsSameSign) {
    auto mock_evse = testing::NiceMock<EvseMock>();
    ON_CALL(mock_evse, get_id).WillByDefault(testing::Return(1));

    // First test with different combinations of charging schedule periods positive and negative.
    auto periods = create_charging_schedule_periods(0, 1, 1, 42.0f);
    periods.at(0).operationMode = OperationModeEnum::CentralSetpoint;
    periods.at(0).setpoint = 5.5f;
    periods.at(0).setpoint_L2 = -5.5f;

    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    auto sut = smart_charging.validate_profile_schedules(profile, &mock_evse);

    EXPECT_EQ(sut, ProfileValidationResultEnum::ChargingSchedulePeriodSignDifference);

    periods.at(0).setpoint = 5.5f;
    periods.at(0).setpoint_L2 = 5.5f;
    periods.at(0).setpoint_L3 = -1.0f;

    profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    sut = smart_charging.validate_profile_schedules(profile, &mock_evse);

    EXPECT_EQ(sut, ProfileValidationResultEnum::ChargingSchedulePeriodSignDifference);

    periods.at(0).setpoint = 5.5f;
    periods.at(0).setpoint_L2 = -5.5f;
    periods.at(0).setpoint_L3 = -1.0f;

    profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    sut = smart_charging.validate_profile_schedules(profile, &mock_evse);

    EXPECT_EQ(sut, ProfileValidationResultEnum::ChargingSchedulePeriodSignDifference);

    periods.at(0).setpoint = -5.5f;
    periods.at(0).setpoint_L2 = 5.5f;
    periods.at(0).setpoint_L3 = -1.0f;

    profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    sut = smart_charging.validate_profile_schedules(profile, &mock_evse);

    EXPECT_EQ(sut, ProfileValidationResultEnum::ChargingSchedulePeriodSignDifference);

    periods.at(0).setpoint = -5.5f;
    periods.at(0).setpoint_L3 = 5.5f;

    profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    sut = smart_charging.validate_profile_schedules(profile, &mock_evse);

    EXPECT_EQ(sut, ProfileValidationResultEnum::ChargingSchedulePeriodSignDifference);

    // Then test with all setpoints having the same sign.
    periods.at(0).setpoint = -5.5f;
    periods.at(0).setpoint_L2 = -5.5f;
    periods.at(0).setpoint_L3 = -1.0f;

    profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    sut = smart_charging.validate_profile_schedules(profile, &mock_evse);

    EXPECT_EQ(sut, ProfileValidationResultEnum::Valid);

    periods.at(0).setpoint = 5.5f;
    periods.at(0).setpoint_L2 = 5.5f;
    periods.at(0).setpoint_L3 = 1.0f;

    profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    sut = smart_charging.validate_profile_schedules(profile, &mock_evse);

    EXPECT_EQ(sut, ProfileValidationResultEnum::Valid);
}
// V2X.05: Reject if setpoint exceeds limit
TEST_F(SmartChargingTestV21, V2X05_SetpointExceedsLimit_Rejected) {
    auto periods = create_charging_schedule_periods(0, 1, std::nullopt, std::nullopt);
    periods.at(0).operationMode = OperationModeEnum::CentralSetpoint;
    periods.at(0).setpoint = 8000.0F;
    periods.at(0).limit = 5000.0F;

    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    auto sut = smart_charging.validate_setpoint_within_limit_range(profile);

    EXPECT_EQ(sut, ProfileValidationResultEnum::ChargingSchedulePeriodSetpointOutOfRange);
}

// V2X.05: Reject if setpoint below dischargeLimit
TEST_F(SmartChargingTestV21, V2X05_SetpointBelowDischargeLimit_Rejected) {
    auto periods = create_charging_schedule_periods(0, 1, std::nullopt, std::nullopt);
    periods.at(0).operationMode = OperationModeEnum::CentralSetpoint;
    periods.at(0).setpoint = -5000.0F;
    periods.at(0).dischargeLimit = -3000.0F;

    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    auto sut = smart_charging.validate_setpoint_within_limit_range(profile);

    EXPECT_EQ(sut, ProfileValidationResultEnum::ChargingSchedulePeriodSetpointOutOfRange);
}

// V2X.05: Accept if setpoint within range
TEST_F(SmartChargingTestV21, V2X05_SetpointWithinRange_Accepted) {
    auto periods = create_charging_schedule_periods(0, 1, std::nullopt, std::nullopt);
    periods.at(0).operationMode = OperationModeEnum::CentralSetpoint;
    periods.at(0).setpoint = 5000.0F;
    periods.at(0).limit = 7000.0F;
    periods.at(0).dischargeLimit = -3000.0F;

    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    auto sut = smart_charging.validate_setpoint_within_limit_range(profile);

    EXPECT_EQ(sut, ProfileValidationResultEnum::Valid);
}

// V2X.05: Accept if setpoint with no limits (limits are optional per Q03.FR.03)
TEST_F(SmartChargingTestV21, V2X05_SetpointWithNoLimits_Accepted) {
    auto periods = create_charging_schedule_periods(0, 1, std::nullopt, std::nullopt);
    periods.at(0).operationMode = OperationModeEnum::CentralSetpoint;
    periods.at(0).setpoint = 5000.0F;

    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    auto sut = smart_charging.validate_setpoint_within_limit_range(profile);

    EXPECT_EQ(sut, ProfileValidationResultEnum::Valid);
}

// V2X.10 (V2X.09 branch): reject non-TxProfile carrying _L2/_L3 fields with PhaseConflict
TEST_F(SmartChargingTestV21, V2X10_NonTxProfile_WithDischargeLimitL2_Rejected) {
    auto periods = create_charging_schedule_periods(0, 1, std::nullopt, std::nullopt);
    periods.at(0).dischargeLimit_L2 = -2000.0F;

    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxDefaultProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")));

    auto sut = smart_charging.validate_phase_conflict(profile);

    EXPECT_EQ(sut, ProfileValidationResultEnum::ChargingSchedulePeriodPhaseConflict);
}

TEST_F(SmartChargingTestV21, V2X10_NonTxProfile_WithSetpointReactiveL3_Rejected) {
    auto periods = create_charging_schedule_periods(0, 1, std::nullopt, std::nullopt);
    periods.at(0).setpointReactive_L3 = 1000.0F;

    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::ChargingStationMaxProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")));

    auto sut = smart_charging.validate_phase_conflict(profile);

    EXPECT_EQ(sut, ProfileValidationResultEnum::ChargingSchedulePeriodPhaseConflict);
}

TEST_F(SmartChargingTestV21, V2X10_TxProfile_WithDischargeLimitL2_Accepted) {
    auto periods = create_charging_schedule_periods(0, 1, std::nullopt, std::nullopt);
    periods.at(0).dischargeLimit_L2 = -2000.0F;

    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxProfile,
        create_charge_schedule(ChargingRateUnitEnum::W, periods, ocpp::DateTime("2024-01-17T17:00:00")), DEFAULT_TX_ID);

    auto sut = smart_charging.validate_phase_conflict(profile);

    EXPECT_EQ(sut, ProfileValidationResultEnum::Valid);
}

TEST_F(SmartChargingTestV21, V2X10_NonTxProfile_NoL2L3Fields_Accepted) {
    auto periods = create_charging_schedule_periods(0, 1, std::nullopt, std::nullopt);
    periods.at(0).limit = 16.0F;

    auto profile = create_charging_profile(
        DEFAULT_PROFILE_ID, ChargingProfilePurposeEnum::TxDefaultProfile,
        create_charge_schedule(ChargingRateUnitEnum::A, periods, ocpp::DateTime("2024-01-17T17:00:00")));

    auto sut = smart_charging.validate_phase_conflict(profile);

    EXPECT_EQ(sut, ProfileValidationResultEnum::Valid);
}

} // namespace ocpp::v2