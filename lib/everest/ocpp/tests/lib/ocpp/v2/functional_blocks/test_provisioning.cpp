// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <atomic>
#include <future>
#include <optional>

#include <boost/asio/io_context.hpp>

#include <component_state_manager_mock.hpp>
#include <connectivity_manager_mock.hpp>
#include <device_model_test_helper.hpp>
#include <evse_manager_fake.hpp>
#include <evse_security_mock.hpp>
#include <firmware_update_mock.hpp>
#include <message_dispatcher_mock.hpp>
#include <mocks/database_handler_mock.hpp>
#include <ocsp_updater_mock.hpp>

#include <ocpp/common/message_queue.hpp>
#include <ocpp/common/types.hpp>
#include <ocpp/v2/device_model.hpp>
#include <ocpp/v2/functional_blocks/availability.hpp>
#include <ocpp/v2/functional_blocks/diagnostics.hpp>
#include <ocpp/v2/functional_blocks/functional_block_context.hpp>
#include <ocpp/v2/functional_blocks/meter_values.hpp>
#include <ocpp/v2/functional_blocks/provisioning.hpp>
#include <ocpp/v2/functional_blocks/security.hpp>
#include <ocpp/v2/functional_blocks/tariff_and_cost.hpp>
#include <ocpp/v2/functional_blocks/transaction.hpp>
#include <ocpp/v2/messages/BootNotification.hpp>
#include <ocpp/v2/messages/Get15118EVCertificate.hpp>
#include <ocpp/v2/messages/GetReport.hpp>
#include <ocpp/v2/messages/GetVariables.hpp>
#include <ocpp/v2/messages/Reset.hpp>
#include <ocpp/v2/messages/SetVariables.hpp>
#include <ocpp/v2/ocpp_types.hpp>

using namespace ocpp;
using namespace ocpp::v2;

namespace {

class AvailabilityMock : public AvailabilityInterface {
public:
    MOCK_METHOD(void, handle_message, (const ocpp::EnhancedMessage<MessageType>&), (override));
    MOCK_METHOD(void, status_notification_req, (std::int32_t, std::int32_t, ConnectorStatusEnum, bool), (override));
    MOCK_METHOD(void, heartbeat_req, (bool), (override));
    MOCK_METHOD(void, handle_scheduled_change_availability_requests, (std::int32_t), (override));
    MOCK_METHOD(void, set_scheduled_change_availability_requests, (std::int32_t, AvailabilityChange), (override));
    MOCK_METHOD(void, drop_non_persistent_scheduled_changes, (), (override));
    MOCK_METHOD(void, set_heartbeat_timer_interval, (const std::chrono::seconds&), (override));
    MOCK_METHOD(void, stop_heartbeat_timer, (), (override));
    MOCK_METHOD(ChangeAvailabilityResponse, change_availability_req, (bool&, const ChangeAvailabilityRequest&),
                (override));
    MOCK_METHOD(void, action_change_availability_req,
                (bool, const ChangeAvailabilityRequest&, const ChangeAvailabilityResponse&), (override));
};

class MeterValuesMock : public MeterValuesInterface {
public:
    MOCK_METHOD(void, handle_message, (const ocpp::EnhancedMessage<MessageType>&), (override));
    MOCK_METHOD(void, update_aligned_data_interval, (), (override));
    MOCK_METHOD(void, on_meter_value, (std::int32_t, const MeterValue&), (override));
    MOCK_METHOD(MeterValue, get_latest_meter_value_filtered,
                (const MeterValue&, ReadingContextEnum, const RequiredComponentVariable&), (override));
    MOCK_METHOD(void, meter_values_req, (std::int32_t, const std::vector<MeterValue>&, bool), (override));
};

class SecurityMock : public SecurityInterface {
public:
    MOCK_METHOD(void, handle_message, (const ocpp::EnhancedMessage<MessageType>&), (override));
    MOCK_METHOD(void, security_event_notification_req,
                (const CiString<50>&, const std::optional<CiString<255>>&, bool, bool, const std::optional<DateTime>&),
                (override));
    MOCK_METHOD(void, sign_certificate_req, (const ocpp::CertificateSigningUseEnum&, bool), (override));
    MOCK_METHOD(std::optional<StatusInfo>, is_sign_certificate_possible, (const ocpp::CertificateSigningUseEnum&),
                (const, override));
    MOCK_METHOD(void, stop_certificate_signed_timer, (), (override));
    MOCK_METHOD(bool, v2g20_certificate_installation_enabled, (), (const, override));
    MOCK_METHOD(void, init_certificate_expiration_check_timers, (), (override));
    MOCK_METHOD(void, stop_certificate_expiration_check_timers, (), (override));
    MOCK_METHOD(Get15118EVCertificateResponse, on_get_15118_ev_certificate_request,
                (const Get15118EVCertificateRequest&), (override));
};

class DiagnosticsMock : public DiagnosticsInterface {
public:
    MOCK_METHOD(void, handle_message, (const ocpp::EnhancedMessage<MessageType>&), (override));
    MOCK_METHOD(void, notify_event_req, (const std::vector<EventData>&), (override));
    MOCK_METHOD(void, stop_monitoring, (), (override));
    MOCK_METHOD(void, start_monitoring, (), (override));
    MOCK_METHOD(void, process_triggered_monitors, (), (override));
};

class TransactionMock : public TransactionInterface {
public:
    MOCK_METHOD(void, handle_message, (const ocpp::EnhancedMessage<MessageType>&), (override));
    MOCK_METHOD(void, on_transaction_started,
                (std::int32_t, std::int32_t, const std::string&, const DateTime&, TriggerReasonEnum, const MeterValue&,
                 const std::optional<IdToken>&, const std::optional<IdToken>&, const std::optional<std::int32_t>&,
                 const std::optional<std::int32_t>&, ChargingStateEnum),
                (override));
    MOCK_METHOD(void, on_transaction_finished,
                (std::int32_t, const DateTime&, const MeterValue&, ReasonEnum, TriggerReasonEnum,
                 const std::optional<IdToken>&, const std::optional<std::string>&, ChargingStateEnum,
                 const std::optional<SignedMeterValue>&),
                (override));
    MOCK_METHOD(void, transaction_event_req,
                (const TransactionEventEnum&, const DateTime&, const Transaction&, const TriggerReasonEnum&,
                 std::int32_t, const std::optional<std::int32_t>&, const std::optional<EVSE>&,
                 const std::optional<IdToken>&, const std::optional<std::vector<MeterValue>>&,
                 const std::optional<std::int32_t>&, bool, const std::optional<std::int32_t>&, bool),
                (override));
    MOCK_METHOD(bool, on_transaction_resumed,
                (std::int32_t, ChargingStateEnum, TriggerReasonEnum, const std::optional<MeterValue>&), (override));
    MOCK_METHOD(void, set_remote_start_id_for_evse, (std::int32_t, IdToken, std::int32_t), (override));
    MOCK_METHOD(void, schedule_reset, (std::optional<std::int32_t>), (override));
};

// An accepted, imminent whole-station reset must suppress auto-reconnect (TC_A_10_CS) without
// closing the live websocket, so a queued TransactionEvent(Ended) can still flush before the
// reboot. Scheduled and rejected resets must leave the connection untouched.
class ProvisioningResetTest : public ::testing::Test {
protected:
    DeviceModelTestHelper dm_helper;
    DeviceModel* dm{nullptr};

    ::testing::NiceMock<MockMessageDispatcher> mock_dispatcher;
    ::testing::NiceMock<ocpp::ConnectivityManagerMock> connectivity_manager;
    std::unique_ptr<EvseManagerFake> evse_manager;
    ::testing::NiceMock<DatabaseHandlerMock> db_handler;
    ocpp::EvseSecurityMock evse_security;
    ::testing::NiceMock<ComponentStateManagerMock> component_state_manager;
    std::atomic<OcppProtocolVersion> ocpp_version{OcppProtocolVersion::v201};

    ::testing::NiceMock<OcspUpdaterMock> ocsp_updater;
    ::testing::NiceMock<AvailabilityMock> availability;
    ::testing::NiceMock<MeterValuesMock> meter_values;
    ::testing::NiceMock<SecurityMock> security;
    ::testing::NiceMock<DiagnosticsMock> diagnostics;
    ::testing::NiceMock<TransactionMock> transaction;
    ::testing::NiceMock<FirmwareUpdateMock> firmware_update;
    std::atomic<RegistrationStatusEnum> registration_status{RegistrationStatusEnum::Accepted};

    boost::asio::io_context io_context;
    std::optional<TariffMessageCallback> tariff_message_cb;
    std::optional<SetRunningCostCallback> set_running_cost_cb;
    std::optional<DefaultPriceCallback> default_price_cb;

    std::unique_ptr<FunctionalBlockContext> fb_context;
    std::unique_ptr<MessageQueue<MessageType>> message_queue;
    std::unique_ptr<TariffAndCost> tariff_and_cost;
    std::unique_ptr<Provisioning> provisioning;

    std::function<bool(json)> send_callback{[](json) { return false; }};

    // Controls / observations for the reset path.
    bool allow_reset{true};
    std::optional<std::optional<std::int32_t>> reset_callback_evse_id;
    std::optional<ResetEnum> reset_callback_type;
    std::optional<ResetStatusEnum> reset_status;
    std::vector<std::pair<std::int32_t, ReasonEnum>> stopped_transactions;

    ProvisioningResetTest() : dm_helper() {
        create_functional_blocks();
    }

    /// \brief Creates the functional blocks on the device model that dm_helper currently holds. Call again after a
    ///        dm_helper function that creates the device model anew.
    void create_functional_blocks() {
        provisioning.reset();
        tariff_and_cost.reset();
        message_queue.reset();
        fb_context.reset();
        dm = dm_helper.get_device_model();
        evse_manager = std::make_unique<EvseManagerFake>(1);

        fb_context =
            std::make_unique<FunctionalBlockContext>(mock_dispatcher, *dm, connectivity_manager, *evse_manager,
                                                     db_handler, evse_security, component_state_manager, ocpp_version);

        MessageQueueConfig<MessageType> mq_config;
        message_queue = std::make_unique<MessageQueue<MessageType>>(
            [this](json message) { return this->send_callback(message); }, mq_config, nullptr);

        tariff_and_cost = std::make_unique<TariffAndCost>(*fb_context, meter_values, tariff_message_cb,
                                                          set_running_cost_cb, default_price_cb, io_context);

        provisioning = std::make_unique<Provisioning>(
            *fb_context, *message_queue, ocsp_updater, availability, meter_values, security, diagnostics, transaction,
            std::nullopt, // time_sync_callback
            std::nullopt, // boot_notification_callback
            std::nullopt, // validate_network_profile_callback
            [this](auto, auto) { return this->allow_reset; },
            [this](std::optional<std::int32_t> evse_id, ResetEnum type) {
                this->reset_callback_evse_id = evse_id;
                this->reset_callback_type = type;
            },
            [this](std::int32_t evse_id, ReasonEnum reason) {
                this->stopped_transactions.emplace_back(evse_id, reason);
                return RequestStartStopStatusEnum::Accepted;
            },
            std::nullopt, // variable_changed_callback
            *tariff_and_cost, registration_status, firmware_update);
    }

    ocpp::EnhancedMessage<MessageType> make_reset_message(ResetEnum type,
                                                          std::optional<std::int32_t> evse_id = std::nullopt) {
        ResetRequest request;
        request.type = type;
        request.evseId = evse_id;
        ocpp::Call<ResetRequest> call(request);
        ocpp::EnhancedMessage<MessageType> enhanced_message;
        enhanced_message.messageType = MessageType::Reset;
        enhanced_message.message = call;
        return enhanced_message;
    }

    void set_variable(const ComponentVariable& component_variable, const std::string& value) {
        ASSERT_EQ(dm->set_value(component_variable.component, component_variable.variable.value(),
                                AttributeEnum::Actual, value, "test", true),
                  SetVariableStatusEnum::Accepted);
    }

    void capture_reset_status() {
        ON_CALL(mock_dispatcher, dispatch_call_result(::testing::_))
            .WillByDefault(::testing::Invoke([this](const json& call_result) {
                this->reset_status = ocpp::v2::conversions::string_to_reset_status_enum(
                    call_result.at(ocpp::CALLRESULT_PAYLOAD).at("status").get<std::string>());
            }));
    }
};

class ProvisioningRegistrationTest : public ProvisioningResetTest,
                                     public ::testing::WithParamInterface<RegistrationStatusEnum> {};

TEST_P(ProvisioningRegistrationTest, FirmwareNotifiedOnlyWhenRegistrationAccepted) {
    const auto status = GetParam();
    EXPECT_CALL(firmware_update, on_registration_accepted()).Times(status == RegistrationStatusEnum::Accepted ? 1 : 0);
    BootNotificationResponse response;
    response.status = status;
    response.currentTime = DateTime();
    response.interval = 86400;
    ocpp::EnhancedMessage<MessageType> message;
    message.messageType = MessageType::BootNotificationResponse;
    message.message = ocpp::CallResult<BootNotificationResponse>(response, MessageId("boot"));
    provisioning->handle_message(message);
    EXPECT_EQ(registration_status, status);
}

INSTANTIATE_TEST_SUITE_P(BootResponses, ProvisioningRegistrationTest,
                         ::testing::Values(RegistrationStatusEnum::Accepted, RegistrationStatusEnum::Pending,
                                           RegistrationStatusEnum::Rejected));

// TC_A_10_CS: Reset(Immediate) whole-station accepted with no active transaction. Auto-reconnect must be suppressed
// (via suppress_reconnect()) so the CSMS-side close after ResetResponse is not redialed before the reboot. The live
// socket must NOT be force-closed here (that is disconnect()'s job); the reboot path closes it.
TEST_F(ProvisioningResetTest, ImmediateWholeStationResetSuppressesReconnect) {
    EXPECT_CALL(connectivity_manager, suppress_reconnect()).Times(1);
    EXPECT_CALL(connectivity_manager, disconnect()).Times(0);
    provisioning->handle_message(make_reset_message(ResetEnum::Immediate));
    EXPECT_TRUE(reset_callback_evse_id.has_value()) << "reset_callback must still fire for an accepted reset";
}

// K01 / TC_B_22_CS regression guard: Reset(Immediate) whole-station accepted WITH an ongoing transaction. The
// transaction is stopped (ImmediateReset) and reconnect is suppressed, but the websocket must stay open so the
// graceful TransactionEvent(Ended) can flush before the reboot. Therefore disconnect() (which closes the socket
// immediately) must NOT be called, only suppress_reconnect().
TEST_F(ProvisioningResetTest, ImmediateWholeStationResetWithTransactionKeepsSocketOpen) {
    evse_manager->open_transaction(1, "test-transaction");
    EXPECT_CALL(connectivity_manager, suppress_reconnect()).Times(1);
    EXPECT_CALL(connectivity_manager, disconnect()).Times(0);
    provisioning->handle_message(make_reset_message(ResetEnum::Immediate));
    EXPECT_TRUE(reset_callback_evse_id.has_value()) << "reset_callback must still fire for an accepted reset";
}

// Reset(OnIdle) with an active transaction is scheduled, not imminent: connection must stay fully up (no suppression).
TEST_F(ProvisioningResetTest, ScheduledResetKeepsConnectionAlive) {
    evse_manager->open_transaction(1, "test-transaction");
    EXPECT_CALL(connectivity_manager, suppress_reconnect()).Times(0);
    EXPECT_CALL(connectivity_manager, disconnect()).Times(0);
    EXPECT_CALL(transaction, schedule_reset(::testing::_)).Times(1);
    provisioning->handle_message(make_reset_message(ResetEnum::OnIdle));
    EXPECT_FALSE(reset_callback_evse_id.has_value()) << "scheduled reset must not fire the reset callback yet";
}

// Evse-specific reset does not reboot the whole station, so the CSMS connection must not be touched.
TEST_F(ProvisioningResetTest, EvseSpecificResetDoesNotSuppressReconnect) {
    EXPECT_CALL(connectivity_manager, suppress_reconnect()).Times(0);
    EXPECT_CALL(connectivity_manager, disconnect()).Times(0);
    provisioning->handle_message(make_reset_message(ResetEnum::Immediate, 1));
}

// Rejected reset must leave the connection untouched (regression guard for the no-reset baseline).
TEST_F(ProvisioningResetTest, RejectedResetDoesNotSuppressReconnect) {
    allow_reset = false;
    EXPECT_CALL(connectivity_manager, suppress_reconnect()).Times(0);
    EXPECT_CALL(connectivity_manager, disconnect()).Times(0);
    provisioning->handle_message(make_reset_message(ResetEnum::Immediate));
    EXPECT_FALSE(reset_callback_evse_id.has_value()) << "rejected reset must not fire the reset callback";
}

// B13.FR.01
TEST_F(ProvisioningResetTest, ImmediateAndResumeRejectedWithoutResumptionTimeout) {
    ocpp_version = OcppProtocolVersion::v21;
    capture_reset_status();
    evse_manager->open_transaction(1, "test-transaction");
    provisioning->handle_message(make_reset_message(ResetEnum::ImmediateAndResume));
    EXPECT_EQ(reset_status, ResetStatusEnum::Rejected);
    EXPECT_FALSE(reset_callback_evse_id.has_value());
    EXPECT_TRUE(stopped_transactions.empty());
}

// B13.FR.01
TEST_F(ProvisioningResetTest, ImmediateAndResumeRejectedWithZeroResumptionTimeout) {
    ocpp_version = OcppProtocolVersion::v21;
    set_variable(ControllerComponentVariables::TxResumptionTimeout, "0");
    capture_reset_status();
    provisioning->handle_message(make_reset_message(ResetEnum::ImmediateAndResume));
    EXPECT_EQ(reset_status, ResetStatusEnum::Rejected);
    EXPECT_FALSE(reset_callback_evse_id.has_value());
}

// B13.FR.03, B13.FR.04: the transaction is kept and announced with ResetCommand
TEST_F(ProvisioningResetTest, ImmediateAndResumeKeepsTransactions) {
    ocpp_version = OcppProtocolVersion::v21;
    set_variable(ControllerComponentVariables::TxResumptionTimeout, "60");
    capture_reset_status();
    evse_manager->open_transaction(1, "test-transaction", DateTime(), true);
    EXPECT_CALL(transaction, transaction_event_req(TransactionEventEnum::Updated, ::testing::_,
                                                   ::testing::Field(&Transaction::transactionId, "test-transaction"),
                                                   TriggerReasonEnum::ResetCommand, ::testing::_, ::testing::_,
                                                   ::testing::_, ::testing::_, ::testing::_, ::testing::_, ::testing::_,
                                                   ::testing::_, ::testing::_))
        .Times(1);
    EXPECT_CALL(connectivity_manager, suppress_reconnect()).Times(1);

    provisioning->handle_message(make_reset_message(ResetEnum::ImmediateAndResume));

    EXPECT_EQ(reset_status, ResetStatusEnum::Accepted);
    EXPECT_TRUE(stopped_transactions.empty());
    ASSERT_TRUE(reset_callback_type.has_value());
    EXPECT_EQ(reset_callback_type.value(), ResetEnum::ImmediateAndResume);
}

// The system can still refuse the reset
TEST_F(ProvisioningResetTest, ImmediateAndResumeRejectedBySystem) {
    ocpp_version = OcppProtocolVersion::v21;
    set_variable(ControllerComponentVariables::TxResumptionTimeout, "60");
    allow_reset = false;
    capture_reset_status();
    provisioning->handle_message(make_reset_message(ResetEnum::ImmediateAndResume));
    EXPECT_EQ(reset_status, ResetStatusEnum::Rejected);
    EXPECT_FALSE(reset_callback_type.has_value());
}

// The ResetCommand event of a station that lost the connection is marked offline
TEST_F(ProvisioningResetTest, ImmediateAndResumeWhileOfflineMarksTheEventOffline) {
    ocpp_version = OcppProtocolVersion::v21;
    set_variable(ControllerComponentVariables::TxResumptionTimeout, "60");
    capture_reset_status();
    evse_manager->open_transaction(1, "test-transaction", DateTime(), true);
    ON_CALL(connectivity_manager, is_websocket_connected()).WillByDefault(::testing::Return(false));
    EXPECT_CALL(transaction,
                transaction_event_req(TransactionEventEnum::Updated, ::testing::_, ::testing::_,
                                      TriggerReasonEnum::ResetCommand, ::testing::_, ::testing::_, ::testing::_,
                                      ::testing::_, ::testing::_, ::testing::_, true, ::testing::_, ::testing::_))
        .Times(1);

    provisioning->handle_message(make_reset_message(ResetEnum::ImmediateAndResume));

    EXPECT_EQ(reset_status, ResetStatusEnum::Accepted);
}

// B12.FR.01: unchanged with resumption enabled
TEST_F(ProvisioningResetTest, OnIdleWithTransactionIsScheduledWithResumptionTimeout) {
    ocpp_version = OcppProtocolVersion::v21;
    set_variable(ControllerComponentVariables::TxResumptionTimeout, "60");
    capture_reset_status();
    evse_manager->open_transaction(1, "test-transaction", DateTime(), true);
    EXPECT_CALL(transaction, schedule_reset(::testing::_)).Times(1);

    provisioning->handle_message(make_reset_message(ResetEnum::OnIdle));

    EXPECT_EQ(reset_status, ResetStatusEnum::Scheduled);
    EXPECT_TRUE(stopped_transactions.empty());
    EXPECT_FALSE(reset_callback_type.has_value());
}

// A transaction started while TxCtrlr.ResumptionTimeout was zero is not in the database and cannot be resumed
TEST_F(ProvisioningResetTest, ImmediateAndResumeStopsATransactionThatIsNotStored) {
    ocpp_version = OcppProtocolVersion::v21;
    set_variable(ControllerComponentVariables::TxResumptionTimeout, "60");
    capture_reset_status();
    evse_manager->open_transaction(1, "test-transaction");
    EXPECT_CALL(transaction, transaction_event_req).Times(0);

    provisioning->handle_message(make_reset_message(ResetEnum::ImmediateAndResume));

    EXPECT_EQ(reset_status, ResetStatusEnum::Accepted);
    ASSERT_EQ(stopped_transactions.size(), 1);
    EXPECT_EQ(stopped_transactions.front().second, ReasonEnum::ImmediateReset);
    ASSERT_TRUE(reset_callback_type.has_value());
    EXPECT_EQ(reset_callback_type.value(), ResetEnum::ImmediateAndResume);
}

// B13.FR.02
TEST_F(ProvisioningResetTest, ImmediateAndResumeWithoutTransactions) {
    ocpp_version = OcppProtocolVersion::v21;
    set_variable(ControllerComponentVariables::TxResumptionTimeout, "60");
    capture_reset_status();
    EXPECT_CALL(transaction, transaction_event_req).Times(0);
    provisioning->handle_message(make_reset_message(ResetEnum::ImmediateAndResume));
    EXPECT_EQ(reset_status, ResetStatusEnum::Accepted);
    ASSERT_TRUE(reset_callback_type.has_value());
    EXPECT_EQ(reset_callback_type.value(), ResetEnum::ImmediateAndResume);
}

TEST_F(ProvisioningResetTest, ImmediateStopsTransactionsByDefault) {
    set_variable(ControllerComponentVariables::ResumeTransactionsOnBoot, "true");
    evse_manager->open_transaction(1, "test-transaction");
    provisioning->handle_message(make_reset_message(ResetEnum::Immediate));
    ASSERT_EQ(stopped_transactions.size(), 1);
    EXPECT_EQ(stopped_transactions.front().second, ReasonEnum::ImmediateReset);
    ASSERT_TRUE(reset_callback_type.has_value());
    EXPECT_EQ(reset_callback_type.value(), ResetEnum::Immediate);
}

// Deviation from OCPP 2.0.1: InternalCtrlr.ResumeTransactionsOnReset makes Immediate keep the transactions
TEST_F(ProvisioningResetTest, ImmediateKeepsTransactionsWithResumeTransactionsOnReset) {
    set_variable(ControllerComponentVariables::ResumeTransactionsOnBoot, "true");
    set_variable(ControllerComponentVariables::ResumeTransactionsOnReset, "true");
    capture_reset_status();
    evse_manager->open_transaction(1, "test-transaction", DateTime(), true);
    EXPECT_CALL(transaction, transaction_event_req(TransactionEventEnum::Updated, ::testing::_, ::testing::_,
                                                   TriggerReasonEnum::ResetCommand, ::testing::_, ::testing::_,
                                                   ::testing::_, ::testing::_, ::testing::_, ::testing::_, ::testing::_,
                                                   ::testing::_, ::testing::_))
        .Times(1);

    provisioning->handle_message(make_reset_message(ResetEnum::Immediate));

    EXPECT_EQ(reset_status, ResetStatusEnum::Accepted);
    EXPECT_TRUE(stopped_transactions.empty());
    ASSERT_TRUE(reset_callback_type.has_value());
    EXPECT_EQ(reset_callback_type.value(), ResetEnum::ImmediateAndResume);
}

// Without stored transactions there is nothing to resume, so the reset stops them as usual
TEST_F(ProvisioningResetTest, ResumeTransactionsOnResetWithoutTransactionResumptionStopsTransactions) {
    set_variable(ControllerComponentVariables::ResumeTransactionsOnReset, "true");
    capture_reset_status();
    evse_manager->open_transaction(1, "test-transaction");
    provisioning->handle_message(make_reset_message(ResetEnum::Immediate));
    EXPECT_EQ(reset_status, ResetStatusEnum::Accepted);
    ASSERT_EQ(stopped_transactions.size(), 1);
    EXPECT_EQ(stopped_transactions.front().second, ReasonEnum::ImmediateReset);
    ASSERT_TRUE(reset_callback_type.has_value());
    EXPECT_EQ(reset_callback_type.value(), ResetEnum::Immediate);
}

using ProvisioningGetVariablesTest = ProvisioningResetTest;

// B06.FR.13: a supported attribute without a value is reported as an empty string
TEST_F(ProvisioningGetVariablesTest, AttributeWithoutValueIsAcceptedWithEmptyValue) {
    ASSERT_TRUE(dm_helper.set_variable_attribute_value_null("SecurityCtrlr", std::nullopt, std::nullopt, std::nullopt,
                                                            "OrganizationName", std::nullopt, AttributeEnum::Actual));
    create_functional_blocks();
    GetVariableData data;
    data.component = ControllerComponentVariables::OrganizationName.component;
    data.variable = ControllerComponentVariables::OrganizationName.variable.value();

    const auto results = provisioning->get_variables({data});

    ASSERT_EQ(results.size(), 1);
    EXPECT_EQ(results[0].attributeStatus, GetVariableStatusEnum::Accepted);
    ASSERT_TRUE(results[0].attributeValue.has_value());
    EXPECT_EQ(results[0].attributeValue.value().get(), "");
    EXPECT_EQ(results[0].attributeType, AttributeEnum::Actual);
}

class ProvisioningBootNotificationTest : public ProvisioningResetTest {
protected:
    void set_device_model_value(const ComponentVariable& cv, const std::string& value) {
        ASSERT_EQ(dm->set_value(cv.component, cv.variable.value(), AttributeEnum::Actual, value, "test", true),
                  SetVariableStatusEnum::Accepted);
    }

    void set_serial_numbers(const std::optional<std::string>& charge_box_serial_number,
                            const std::optional<std::string>& charge_point_serial_number) {
        const auto& box = ControllerComponentVariables::ChargeBoxSerialNumber;
        const auto& point = ControllerComponentVariables::ChargePointSerialNumber;
        for (const auto* serial_number : {&box, &point}) {
            ASSERT_TRUE(dm_helper.set_variable_attribute_value_null("InternalCtrlr", std::nullopt, std::nullopt,
                                                                    std::nullopt, serial_number->variable->name.get(),
                                                                    std::nullopt, AttributeEnum::Actual));
        }
        create_functional_blocks();
        if (charge_box_serial_number.has_value()) {
            ASSERT_EQ(dm->set_value(box.component, box.variable.value(), AttributeEnum::Actual,
                                    charge_box_serial_number.value(), "test", true),
                      SetVariableStatusEnum::Accepted);
        }
        if (charge_point_serial_number.has_value()) {
            ASSERT_EQ(dm->set_value(point.component, point.variable.value(), AttributeEnum::Actual,
                                    charge_point_serial_number.value(), "test", true),
                      SetVariableStatusEnum::Accepted);
        }
    }

    json send_boot_notification() {
        json call;
        EXPECT_CALL(mock_dispatcher, dispatch_call(::testing::_, ::testing::_)).WillOnce(::testing::SaveArg<0>(&call));
        provisioning->boot_notification_req(BootReasonEnum::PowerUp);
        return call.at(ocpp::CALL_PAYLOAD).at("chargingStation");
    }
};

TEST_F(ProvisioningBootNotificationTest, SerialNumberIsChargeBoxSerialNumberWhenOnlyItIsSet) {
    set_serial_numbers("box", std::nullopt);
    EXPECT_EQ(send_boot_notification().at("serialNumber"), "box");
}

TEST_F(ProvisioningBootNotificationTest, SerialNumberFallsBackToChargePointSerialNumber) {
    set_serial_numbers(std::nullopt, "point");
    EXPECT_EQ(send_boot_notification().at("serialNumber"), "point");
}

TEST_F(ProvisioningBootNotificationTest, SerialNumberPrefersChargeBoxSerialNumberOverChargePointSerialNumber) {
    set_serial_numbers("box", "point");
    EXPECT_EQ(send_boot_notification().at("serialNumber"), "box");
}

TEST_F(ProvisioningBootNotificationTest, EmptyChargeBoxSerialNumberFallsBackToChargePointSerialNumber) {
    set_serial_numbers("", "point");
    EXPECT_EQ(send_boot_notification().at("serialNumber"), "point");
}

TEST_F(ProvisioningBootNotificationTest, SerialNumberIsOmittedWhenNeitherIsSet) {
    set_serial_numbers(std::nullopt, std::nullopt);
    EXPECT_FALSE(send_boot_notification().contains("serialNumber"));
}

// Hot reconfiguration of the per-slot MessageTimeout: a write to the active NetworkConfiguration
// slot must be applied to the live connection immediately (no reconnect), a write to any other
// slot is only picked up on the next connect.
using ProvisioningVariableChangedTest = ProvisioningResetTest;

namespace {
SetVariableData make_slot_message_timeout(const std::string& slot, const std::string& value) {
    SetVariableData data;
    data.component.name = "NetworkConfiguration";
    data.component.instance = slot;
    data.variable.name = "MessageTimeout";
    data.attributeValue = value;
    return data;
}

void set_active_network_profile(DeviceModel& dm, const std::string& slot) {
    ASSERT_TRUE(ControllerComponentVariables::ActiveNetworkProfile.variable.has_value());
    ASSERT_EQ(dm.set_read_only_value(ControllerComponentVariables::ActiveNetworkProfile.component,
                                     ControllerComponentVariables::ActiveNetworkProfile.variable.value(),
                                     AttributeEnum::Actual, slot, "test"),
              SetVariableStatusEnum::Accepted);
}
} // namespace

TEST_F(ProvisioningVariableChangedTest, MessageTimeoutOnActiveSlotAppliesWithoutReconnect) {
    set_active_network_profile(*dm, "1");
    EXPECT_CALL(connectivity_manager, set_websocket_connection_options_without_reconnect()).Times(1);
    provisioning->on_variable_changed(make_slot_message_timeout("1", "45"));
}

TEST_F(ProvisioningVariableChangedTest, MessageTimeoutOnInactiveSlotIsDeferred) {
    set_active_network_profile(*dm, "1");
    EXPECT_CALL(connectivity_manager, set_websocket_connection_options_without_reconnect()).Times(0);
    provisioning->on_variable_changed(make_slot_message_timeout("2", "45"));
}

// A BasicAuthPassword change on a security profile below 3 reconnects with the new password only once no CALL is in
// flight, so the answer to that CALL is not lost with the old connection.
class ProvisioningBasicAuthPasswordTest : public ProvisioningResetTest {
protected:
    std::promise<void> call_sent;

    ProvisioningBasicAuthPasswordTest() {
        const auto& security_profile = ControllerComponentVariables::SecurityProfile;
        EXPECT_EQ(dm->set_value(security_profile.component, security_profile.variable.value(), AttributeEnum::Actual,
                                "1", "test", true),
                  SetVariableStatusEnum::Accepted);

        send_callback = [this](json) {
            this->call_sent.set_value();
            return true;
        };
        message_queue->start();
        message_queue->set_registration_status_accepted();
        message_queue->resume(std::chrono::seconds(0));
    }

    ~ProvisioningBasicAuthPasswordTest() override {
        message_queue->stop();
    }

    static SetVariableData make_basic_auth_password(const std::string& value) {
        SetVariableData data;
        data.component = ControllerComponentVariables::BasicAuthPassword.component;
        data.variable = ControllerComponentVariables::BasicAuthPassword.variable.value();
        data.attributeValue = value;
        return data;
    }
};

TEST_F(ProvisioningBasicAuthPasswordTest, PasswordAppliedAtOnceWhenNothingInFlight) {
    std::promise<void> key_set;
    auto key_set_future = key_set.get_future();
    EXPECT_CALL(connectivity_manager, set_websocket_authorization_key("0123456789abcdef"))
        .WillOnce(::testing::Invoke([&key_set](const std::string&) { key_set.set_value(); }));
    provisioning->on_variable_changed(make_basic_auth_password("0123456789abcdef"));
    EXPECT_EQ(key_set_future.wait_for(std::chrono::seconds(1)), std::future_status::ready);
}

TEST_F(ProvisioningBasicAuthPasswordTest, PasswordAppliedAfterCallInFlightIsAnswered) {
    std::promise<std::string> key_set;
    auto key_set_future = key_set.get_future();
    EXPECT_CALL(connectivity_manager, set_websocket_authorization_key(::testing::_))
        .WillOnce(::testing::Invoke([&key_set](const std::string& key) { key_set.set_value(key); }));

    message_queue->push_call(json{2, "in-flight", "Heartbeat", json::object()});
    ASSERT_EQ(call_sent.get_future().wait_for(std::chrono::seconds(1)), std::future_status::ready);

    provisioning->on_variable_changed(make_basic_auth_password("0123456789abcdef"));
    EXPECT_EQ(key_set_future.wait_for(std::chrono::milliseconds(100)), std::future_status::timeout);

    message_queue->receive(json{3, "in-flight", {{"currentTime", DateTime().to_rfc3339()}}}.dump());
    ASSERT_EQ(key_set_future.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_EQ(key_set_future.get(), "0123456789abcdef");
}

class ProvisioningSetVariablesTest : public ProvisioningResetTest {
protected:
    static constexpr auto heartbeat_interval_before = "900";

    void SetUp() override {
        const auto& items = ControllerComponentVariables::ItemsPerMessageSetVariables;
        ASSERT_EQ(dm->set_value(items.component, items.variable.value(), AttributeEnum::Actual, "2", "test", true),
                  SetVariableStatusEnum::Accepted);
        const auto& heartbeat = ControllerComponentVariables::HeartbeatInterval;
        ASSERT_EQ(dm->set_value(heartbeat.component, heartbeat.variable.value(), AttributeEnum::Actual,
                                heartbeat_interval_before, "test"),
                  SetVariableStatusEnum::Accepted);
    }

    static SetVariableData make_heartbeat_interval(const std::string& value) {
        SetVariableData data;
        data.component = ControllerComponentVariables::HeartbeatInterval.component;
        data.variable = ControllerComponentVariables::HeartbeatInterval.variable.value();
        data.attributeValue = value;
        return data;
    }

    static ocpp::EnhancedMessage<MessageType> make_set_variables_message(std::vector<SetVariableData> data) {
        SetVariablesRequest request;
        request.setVariableData = std::move(data);
        ocpp::Call<SetVariablesRequest> call(request);
        ocpp::EnhancedMessage<MessageType> enhanced_message;
        enhanced_message.messageType = MessageType::SetVariables;
        enhanced_message.message = call;
        enhanced_message.call_message = enhanced_message.message;
        enhanced_message.message_size = enhanced_message.message.dump().size();
        return enhanced_message;
    }

    std::string heartbeat_interval() {
        const auto& heartbeat = ControllerComponentVariables::HeartbeatInterval;
        return dm->get_value<std::string>(heartbeat);
    }
};

TEST_F(ProvisioningSetVariablesTest, RequestOverItemsPerMessageIsAnsweredWithCallErrorAndNotApplied) {
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(::testing::_)).Times(0);
    EXPECT_CALL(mock_dispatcher, dispatch_call_error(::testing::_)).WillOnce([](const json& call_error) {
        EXPECT_EQ(call_error.at(2), "OccurrenceConstraintViolation");
    });

    provisioning->handle_message(make_set_variables_message(
        {make_heartbeat_interval("60"), make_heartbeat_interval("61"), make_heartbeat_interval("62")}));

    EXPECT_EQ(heartbeat_interval(), heartbeat_interval_before);
}

TEST_F(ProvisioningSetVariablesTest, RequestAtItemsPerMessageIsApplied) {
    EXPECT_CALL(mock_dispatcher, dispatch_call_error(::testing::_)).Times(0);
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(::testing::_)).Times(1);

    provisioning->handle_message(
        make_set_variables_message({make_heartbeat_interval("60"), make_heartbeat_interval("61")}));

    EXPECT_EQ(heartbeat_interval(), "61");
}

class ProvisioningItemsPerMessageTest : public ProvisioningResetTest {
protected:
    void set_limit(const RequiredComponentVariable& limit, const std::string& value) {
        ASSERT_EQ(dm->set_value(limit.component, limit.variable.value(), AttributeEnum::Actual, value, "test", true),
                  SetVariableStatusEnum::Accepted);
    }

    template <typename Request>
    static ocpp::EnhancedMessage<MessageType> make_message(const Request& request, const MessageType type) {
        ocpp::Call<Request> call(request);
        ocpp::EnhancedMessage<MessageType> enhanced_message;
        enhanced_message.messageType = type;
        enhanced_message.message = call;
        enhanced_message.call_message = enhanced_message.message;
        enhanced_message.message_size = enhanced_message.message.dump().size();
        return enhanced_message;
    }

    void expect_occurrence_constraint_violation() {
        EXPECT_CALL(mock_dispatcher, dispatch_call_result(::testing::_)).Times(0);
        EXPECT_CALL(mock_dispatcher, dispatch_call_error(::testing::_)).WillOnce([](const json& call_error) {
            EXPECT_EQ(call_error.at(2), "OccurrenceConstraintViolation");
        });
    }
};

// B06.FR.16, with the error code of OCPP-J
TEST_F(ProvisioningItemsPerMessageTest, GetVariablesOverItemsPerMessageIsAnsweredWithCallError) {
    set_limit(ControllerComponentVariables::ItemsPerMessageGetVariables, "1");
    GetVariableData data;
    data.component = ControllerComponentVariables::OrganizationName.component;
    data.variable = ControllerComponentVariables::OrganizationName.variable.value();
    GetVariablesRequest request;
    request.getVariableData = {data, data};
    expect_occurrence_constraint_violation();

    provisioning->handle_message(make_message(request, MessageType::GetVariables));
}

// B08.FR.17, with the error code of OCPP-J
TEST_F(ProvisioningItemsPerMessageTest, GetReportOverItemsPerMessageIsAnsweredWithCallError) {
    set_limit(ControllerComponentVariables::ItemsPerMessageGetReport, "1");
    ComponentVariable component_variable;
    component_variable.component = ControllerComponentVariables::OrganizationName.component;
    component_variable.variable = ControllerComponentVariables::OrganizationName.variable;
    GetReportRequest request;
    request.requestId = 1;
    request.componentVariable = std::vector<ComponentVariable>{component_variable, component_variable};
    expect_occurrence_constraint_violation();

    provisioning->handle_message(make_message(request, MessageType::GetReport));
}

TEST_F(ProvisioningBootNotificationTest, ModemInformationIsSent) {
    ASSERT_NO_FATAL_FAILURE(set_device_model_value(ControllerComponentVariables::ICCID, "8914800000000000000"));
    ASSERT_NO_FATAL_FAILURE(set_device_model_value(ControllerComponentVariables::IMSI, "262012345678901"));
    const auto modem = send_boot_notification().at("modem");
    EXPECT_EQ(modem.at("iccid"), "8914800000000000000");
    EXPECT_EQ(modem.at("imsi"), "262012345678901");
}

TEST_F(ProvisioningBootNotificationTest, UndefinedModemInformationIsOmitted) {
    EXPECT_FALSE(send_boot_notification().contains("modem"));
}

TEST_F(ProvisioningBootNotificationTest, EmptyModemInformationIsOmitted) {
    ASSERT_NO_FATAL_FAILURE(set_device_model_value(ControllerComponentVariables::ICCID, ""));
    ASSERT_NO_FATAL_FAILURE(set_device_model_value(ControllerComponentVariables::IMSI, ""));
    EXPECT_FALSE(send_boot_notification().contains("modem"));
}

TEST_F(ProvisioningBootNotificationTest, OnlyEmptyModemFieldIsOmitted) {
    ASSERT_NO_FATAL_FAILURE(set_device_model_value(ControllerComponentVariables::ICCID, "8914800000000000000"));
    ASSERT_NO_FATAL_FAILURE(set_device_model_value(ControllerComponentVariables::IMSI, ""));
    const auto modem = send_boot_notification().at("modem");
    EXPECT_EQ(modem.at("iccid"), "8914800000000000000");
    EXPECT_FALSE(modem.contains("imsi"));
}

TEST_F(ProvisioningBootNotificationTest, EmptyRequiredFieldsAreSentAndEmptyOptionalFieldsAreOmitted) {
    ASSERT_NO_FATAL_FAILURE(set_device_model_value(ControllerComponentVariables::ChargePointModel, ""));
    ASSERT_NO_FATAL_FAILURE(set_device_model_value(ControllerComponentVariables::ChargePointVendor, ""));
    ASSERT_NO_FATAL_FAILURE(set_device_model_value(ControllerComponentVariables::FirmwareVersion, ""));
    ASSERT_NO_FATAL_FAILURE(set_device_model_value(ControllerComponentVariables::ChargeBoxSerialNumber, ""));

    const auto charging_station = send_boot_notification();
    EXPECT_EQ(charging_station.at("model"), "");
    EXPECT_EQ(charging_station.at("vendorName"), "");
    EXPECT_FALSE(charging_station.contains("firmwareVersion"));
    EXPECT_FALSE(charging_station.contains("serialNumber"));
}

TEST_F(ProvisioningBootNotificationTest, MaximumLengthFieldsAreSent) {
    ASSERT_NO_FATAL_FAILURE(
        set_device_model_value(ControllerComponentVariables::ChargePointModel, std::string(20, 'm')));
    ASSERT_NO_FATAL_FAILURE(
        set_device_model_value(ControllerComponentVariables::ChargePointVendor, std::string(50, 'v')));
    ASSERT_NO_FATAL_FAILURE(
        set_device_model_value(ControllerComponentVariables::FirmwareVersion, std::string(50, 'f')));
    ASSERT_NO_FATAL_FAILURE(
        set_device_model_value(ControllerComponentVariables::ChargeBoxSerialNumber, std::string(25, 's')));

    const auto charging_station = send_boot_notification();
    EXPECT_EQ(charging_station.at("model").get<std::string>().size(), 20);
    EXPECT_EQ(charging_station.at("vendorName").get<std::string>().size(), 50);
    EXPECT_EQ(charging_station.at("firmwareVersion").get<std::string>().size(), 50);
    EXPECT_EQ(charging_station.at("serialNumber").get<std::string>().size(), 25);
}

TEST_F(ProvisioningBootNotificationTest, InvalidModelPreventsBootNotification) {
    ASSERT_NO_FATAL_FAILURE(
        set_device_model_value(ControllerComponentVariables::ChargePointModel, std::string(21, 'm')));

    EXPECT_CALL(mock_dispatcher, dispatch_call(::testing::_, ::testing::_)).Times(0);
    provisioning->boot_notification_req(BootReasonEnum::PowerUp);
}

TEST_F(ProvisioningBootNotificationTest, InvalidVendorNamePreventsBootNotification) {
    ASSERT_NO_FATAL_FAILURE(
        set_device_model_value(ControllerComponentVariables::ChargePointVendor, std::string(51, 'v')));

    EXPECT_CALL(mock_dispatcher, dispatch_call(::testing::_, ::testing::_)).Times(0);
    provisioning->boot_notification_req(BootReasonEnum::PowerUp);
}

TEST_F(ProvisioningBootNotificationTest, InvalidOptionalFieldsAreOmitted) {
    ASSERT_NO_FATAL_FAILURE(
        set_device_model_value(ControllerComponentVariables::FirmwareVersion, std::string(51, 'f')));
    ASSERT_NO_FATAL_FAILURE(
        set_device_model_value(ControllerComponentVariables::ChargeBoxSerialNumber, std::string(26, 's')));
    ASSERT_NO_FATAL_FAILURE(set_device_model_value(ControllerComponentVariables::ICCID, std::string(21, 'i')));
    ASSERT_NO_FATAL_FAILURE(set_device_model_value(ControllerComponentVariables::IMSI, std::string(21, 'm')));

    const auto charging_station = send_boot_notification();
    EXPECT_FALSE(charging_station.contains("firmwareVersion"));
    EXPECT_FALSE(charging_station.contains("serialNumber"));
    EXPECT_FALSE(charging_station.contains("modem"));
}

} // namespace
