// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <ocpp/v2/functional_blocks/transaction.hpp>

#include <ocpp/v2/ctrlr_component_variables.hpp>
#include <ocpp/v2/device_model.hpp>
#include <ocpp/v2/functional_blocks/authorization.hpp>
#include <ocpp/v2/functional_blocks/availability.hpp>
#include <ocpp/v2/functional_blocks/functional_block_context.hpp>
#include <ocpp/v2/functional_blocks/tariff_and_cost.hpp>
#include <ocpp/v2/messages/Authorize.hpp>
#include <ocpp/v2/messages/TransactionEvent.hpp>

#include "component_state_manager_mock.hpp"
#include "connectivity_manager_mock.hpp"
#include "device_model_test_helper.hpp"
#include "evse_manager_fake.hpp"
#include "evse_security_mock.hpp"
#include "message_dispatcher_mock.hpp"
#include "mocks/database_handler_mock.hpp"
#include "smart_charging_mock.hpp"

using namespace ocpp::v2;
using ::testing::_;
using ::testing::Return;

namespace {

class AuthorizationStub : public AuthorizationInterface {
public:
    void handle_message(const ocpp::EnhancedMessage<MessageType>& /*message*/) override {
    }
    void start_auth_cache_cleanup_thread() override {
    }
    AuthorizeResponse authorize_req(const IdToken /*id_token*/,
                                    const std::optional<ocpp::CiString<10000>>& /*certificate*/,
                                    const std::optional<std::vector<OCSPRequestData>>& /*ocsp_request_data*/) override {
        return {};
    }
    void trigger_authorization_cache_cleanup() override {
    }
    void update_authorization_cache_size() override {
    }
    bool is_auth_cache_ctrlr_enabled() override {
        return false;
    }
    void authorization_cache_insert_entry(const std::string& /*id_token_hash*/,
                                          const IdTokenInfo& /*id_token_info*/) override {
    }
    std::optional<AuthorizationCacheEntry>
    authorization_cache_get_entry(const std::string& /*id_token_hash*/) override {
        return std::nullopt;
    }
    void authorization_cache_delete_entry(const std::string& /*id_token_hash*/) override {
    }
    AuthorizeResponse
    validate_token(const IdToken /*id_token*/, const std::optional<ocpp::CiString<10000>>& /*certificate*/,
                   const std::optional<std::vector<OCSPRequestData>>& /*ocsp_request_data*/) override {
        return {};
    }
};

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

class TariffAndCostMock : public TariffAndCostInterface {
public:
    MOCK_METHOD(void, handle_message, (const ocpp::EnhancedMessage<MessageType>&), (override));
    MOCK_METHOD(void, handle_cost_and_tariff,
                (const TransactionEventResponse&, const TransactionEventRequest&, const json&), (override));
    MOCK_METHOD(void, send_total_cost_fallback_message, (const std::string&), (override));
    MOCK_METHOD(void, ensure_personal_message, (IdTokenInfo&, bool), (override));
    MOCK_METHOD(void, publish_default_price, (bool), (override));
};

constexpr std::int32_t EVSE_ID = 1;
const std::string TRANSACTION_ID = "resumed-transaction";

MeterValue meter_value_with_energy_and_voltage() {
    SampledValue energy;
    energy.value = 1234.0F;
    energy.measurand = MeasurandEnum::Energy_Active_Import_Register;
    energy.context = ReadingContextEnum::Sample_Periodic;
    SampledValue voltage;
    voltage.value = 230.0F;
    voltage.measurand = MeasurandEnum::Voltage;
    voltage.context = ReadingContextEnum::Sample_Periodic;
    MeterValue meter_value;
    meter_value.timestamp = ocpp::DateTime();
    meter_value.sampledValue = {energy, voltage};
    return meter_value;
}

/// \brief Tests for transactions resumed after a restart (OCPP 2.1 E17)
class TransactionResumedTest : public ::testing::Test {
protected:
    DeviceModelTestHelper device_model_test_helper;
    MockMessageDispatcher mock_dispatcher;
    DeviceModel* device_model;
    ::testing::NiceMock<ocpp::ConnectivityManagerMock> connectivity_manager;
    ::testing::NiceMock<DatabaseHandlerMock> database_handler_mock;
    ocpp::EvseSecurityMock evse_security;
    EvseManagerFake evse_manager;
    ::testing::NiceMock<ComponentStateManagerMock> component_state_manager;
    std::atomic<ocpp::OcppProtocolVersion> ocpp_version;
    FunctionalBlockContext functional_block_context;
    ocpp::MessageQueue<MessageType> message_queue;
    AuthorizationStub authorization;
    ::testing::NiceMock<AvailabilityMock> availability;
    ::testing::NiceMock<SmartChargingMock> smart_charging;
    ::testing::NiceMock<TariffAndCostMock> tariff_and_cost;
    TransactionBlock transaction_block;

    TransactionResumedTest() :
        device_model(device_model_test_helper.get_device_model()),
        evse_manager(2),
        ocpp_version(ocpp::OcppProtocolVersion::v21),
        functional_block_context{
            this->mock_dispatcher,       *this->device_model, this->connectivity_manager,    this->evse_manager,
            this->database_handler_mock, this->evse_security, this->component_state_manager, this->ocpp_version},
        message_queue([](json /*message*/) { return false; }, ocpp::MessageQueueConfig<MessageType>{}, nullptr),
        transaction_block(
            functional_block_context, message_queue, authorization, availability, &smart_charging, tariff_and_cost,
            [](const std::int32_t /*evse_id*/, const ReasonEnum& /*reason*/) {
                return RequestStartStopStatusEnum::Accepted;
            },
            [](const std::int32_t /*evse_id*/) {}, std::nullopt, std::nullopt,
            [](const std::optional<const std::int32_t> /*evse_id*/, const ResetEnum& /*reset_type*/) {}) {
    }

    void set_tx_updated_measurands(const std::string& measurands) {
        const auto& cv = ControllerComponentVariables::SampledDataTxUpdatedMeasurands;
        ASSERT_EQ(this->device_model->set_value(cv.component, cv.variable.value(), AttributeEnum::Actual, measurands,
                                                "test", true),
                  SetVariableStatusEnum::Accepted);
    }

    void set_sign_readings(const bool sign) {
        const auto& cv = ControllerComponentVariables::SampledDataSignReadings;
        ASSERT_EQ(this->device_model->set_value(cv.component, cv.variable.value(), AttributeEnum::Actual,
                                                sign ? "true" : "false", "test", true),
                  SetVariableStatusEnum::Accepted);
    }

    static SignedMeterValue signed_meter_value(const std::string& data) {
        SignedMeterValue signed_value;
        signed_value.signedMeterData = data;
        signed_value.signingMethod = "ECDSA-secp256r1-SHA256";
        signed_value.encodingMethod = "OCMF";
        return signed_value;
    }

    /// \brief The closed record of the interrupted part and the start of the new one
    static MeterValue signed_interruption_values() {
        SampledValue closed;
        closed.value = 1234.0F;
        closed.measurand = MeasurandEnum::Energy_Active_Import_Register;
        closed.context = ReadingContextEnum::Interruption_Begin;
        closed.signedMeterValue = signed_meter_value("closed record");
        SampledValue started = closed;
        started.context = ReadingContextEnum::Interruption_End;
        started.signedMeterValue = signed_meter_value("new record");
        MeterValue meter_value;
        meter_value.timestamp = ocpp::DateTime();
        meter_value.sampledValue = {closed, started};
        return meter_value;
    }

    /// \brief Opens the transaction on EVSE_ID that is resumed. Its seqNo continues from \p seq_no
    void open_transaction(const std::int32_t seq_no) {
        this->evse_manager.open_transaction(EVSE_ID, TRANSACTION_ID);
        auto& transaction = this->evse_manager.get_mock(EVSE_ID).get_transaction();
        transaction->connector_id = 1;
        transaction->seq_no = seq_no;
    }
};

} // namespace

TEST_F(TransactionResumedTest, ResumedTransactionSendsTxResumed) {
    open_transaction(4);
    EXPECT_CALL(this->evse_manager.get_mock(EVSE_ID), resume_transaction(ChargingStateEnum::SuspendedEVSE))
        .WillOnce(Return(true));
    ON_CALL(this->connectivity_manager, is_websocket_connected()).WillByDefault(Return(true));
    json call;
    EXPECT_CALL(this->mock_dispatcher, dispatch_call(_, false)).WillOnce([&call](const json& c, bool) { call = c; });

    EXPECT_TRUE(this->transaction_block.on_transaction_resumed(EVSE_ID, ChargingStateEnum::SuspendedEVSE,
                                                               TriggerReasonEnum::TxResumed, std::nullopt));

    ASSERT_EQ(call.at(ocpp::CALL_ACTION).get<std::string>(), "TransactionEvent");
    const TransactionEventRequest request = call.at(ocpp::CALL_PAYLOAD);
    EXPECT_EQ(request.eventType, TransactionEventEnum::Updated);
    EXPECT_EQ(request.triggerReason, TriggerReasonEnum::TxResumed);
    EXPECT_EQ(request.transactionInfo.transactionId.get(), TRANSACTION_ID);
    EXPECT_EQ(request.transactionInfo.chargingState, ChargingStateEnum::SuspendedEVSE);
    // The seqNo continues from the transaction before the restart
    EXPECT_EQ(request.seqNo, 4);
    ASSERT_TRUE(request.evse.has_value());
    EXPECT_EQ(request.evse->id, EVSE_ID);
    EXPECT_EQ(request.evse->connectorId, 1);
    EXPECT_EQ(request.offline, std::optional<bool>{false});
}

TEST_F(TransactionResumedTest, MeterValueOfEvseHasInterruptionEndContextAndConfiguredMeasurands) {
    set_tx_updated_measurands("Energy.Active.Import.Register");
    open_transaction(1);
    ON_CALL(this->evse_manager.get_mock(EVSE_ID), get_meter_value())
        .WillByDefault(Return(meter_value_with_energy_and_voltage()));
    EXPECT_CALL(this->evse_manager.get_mock(EVSE_ID), resume_transaction(_)).WillOnce(Return(true));
    json call;
    EXPECT_CALL(this->mock_dispatcher, dispatch_call(_, false)).WillOnce([&call](const json& c, bool) { call = c; });

    EXPECT_TRUE(this->transaction_block.on_transaction_resumed(EVSE_ID, ChargingStateEnum::Charging,
                                                               TriggerReasonEnum::TxResumed, std::nullopt));

    const TransactionEventRequest request = call.at(ocpp::CALL_PAYLOAD);
    ASSERT_TRUE(request.meterValue.has_value());
    ASSERT_EQ(request.meterValue->size(), 1);
    const auto& sampled_values = request.meterValue->at(0).sampledValue;
    ASSERT_EQ(sampled_values.size(), 1);
    EXPECT_EQ(sampled_values.at(0).measurand, MeasurandEnum::Energy_Active_Import_Register);
    EXPECT_EQ(sampled_values.at(0).context, ReadingContextEnum::Interruption_End);
    EXPECT_FLOAT_EQ(sampled_values.at(0).value, 1234.0F);
}

TEST_F(TransactionResumedTest, SignedInterruptionValuesAreAddedIfReadingsAreSigned) {
    set_tx_updated_measurands("Energy.Active.Import.Register");
    set_sign_readings(true);
    open_transaction(1);
    auto reading = meter_value_with_energy_and_voltage();
    reading.sampledValue.at(0).signedMeterValue = signed_meter_value("reading");
    ON_CALL(this->evse_manager.get_mock(EVSE_ID), get_meter_value()).WillByDefault(Return(reading));
    EXPECT_CALL(this->evse_manager.get_mock(EVSE_ID), resume_transaction(_)).WillOnce(Return(true));
    json call;
    EXPECT_CALL(this->mock_dispatcher, dispatch_call(_, false)).WillOnce([&call](const json& c, bool) { call = c; });

    EXPECT_TRUE(this->transaction_block.on_transaction_resumed(
        EVSE_ID, ChargingStateEnum::Charging, TriggerReasonEnum::TxResumed, signed_interruption_values()));

    const TransactionEventRequest request = call.at(ocpp::CALL_PAYLOAD);
    ASSERT_TRUE(request.meterValue.has_value());
    ASSERT_EQ(request.meterValue->size(), 2);
    const auto& reading_values = request.meterValue->at(0).sampledValue;
    ASSERT_EQ(reading_values.size(), 1);
    ASSERT_TRUE(reading_values.at(0).signedMeterValue.has_value());
    EXPECT_EQ(reading_values.at(0).signedMeterValue->signedMeterData.get(), "reading");
    const auto& interruption_values = request.meterValue->at(1).sampledValue;
    ASSERT_EQ(interruption_values.size(), 2);
    EXPECT_EQ(interruption_values.at(0).context, ReadingContextEnum::Interruption_Begin);
    EXPECT_EQ(interruption_values.at(0).signedMeterValue->signedMeterData.get(), "closed record");
    EXPECT_EQ(interruption_values.at(1).context, ReadingContextEnum::Interruption_End);
    EXPECT_EQ(interruption_values.at(1).signedMeterValue->signedMeterData.get(), "new record");
}

TEST_F(TransactionResumedTest, NoSignedDataIfReadingsAreNotSigned) {
    set_tx_updated_measurands("Energy.Active.Import.Register");
    set_sign_readings(false);
    open_transaction(1);
    auto reading = meter_value_with_energy_and_voltage();
    reading.sampledValue.at(0).signedMeterValue = signed_meter_value("reading");
    ON_CALL(this->evse_manager.get_mock(EVSE_ID), get_meter_value()).WillByDefault(Return(reading));
    EXPECT_CALL(this->evse_manager.get_mock(EVSE_ID), resume_transaction(_)).WillOnce(Return(true));
    json call;
    EXPECT_CALL(this->mock_dispatcher, dispatch_call(_, false)).WillOnce([&call](const json& c, bool) { call = c; });

    EXPECT_TRUE(this->transaction_block.on_transaction_resumed(
        EVSE_ID, ChargingStateEnum::Charging, TriggerReasonEnum::TxResumed, signed_interruption_values()));

    const TransactionEventRequest request = call.at(ocpp::CALL_PAYLOAD);
    ASSERT_TRUE(request.meterValue.has_value());
    ASSERT_EQ(request.meterValue->size(), 1);
    ASSERT_EQ(request.meterValue->at(0).sampledValue.size(), 1);
    EXPECT_EQ(request.meterValue->at(0).sampledValue.at(0).context, ReadingContextEnum::Interruption_End);
    EXPECT_FALSE(request.meterValue->at(0).sampledValue.at(0).signedMeterValue.has_value());
}

TEST_F(TransactionResumedTest, WithoutMeterValueOfEvseNoMeterValueIsSent) {
    open_transaction(1);
    EXPECT_CALL(this->evse_manager.get_mock(EVSE_ID), resume_transaction(_)).WillOnce(Return(true));
    json call;
    EXPECT_CALL(this->mock_dispatcher, dispatch_call(_, false)).WillOnce([&call](const json& c, bool) { call = c; });

    EXPECT_TRUE(this->transaction_block.on_transaction_resumed(EVSE_ID, ChargingStateEnum::Charging,
                                                               TriggerReasonEnum::TxResumed, std::nullopt));

    const TransactionEventRequest request = call.at(ocpp::CALL_PAYLOAD);
    EXPECT_FALSE(request.meterValue.has_value());
}

TEST_F(TransactionResumedTest, ResumedWhileOfflineIsMarkedOffline) {
    open_transaction(1);
    EXPECT_CALL(this->evse_manager.get_mock(EVSE_ID), resume_transaction(_)).WillOnce(Return(true));
    ON_CALL(this->connectivity_manager, is_websocket_connected()).WillByDefault(Return(false));
    json call;
    EXPECT_CALL(this->mock_dispatcher, dispatch_call(_, false)).WillOnce([&call](const json& c, bool) { call = c; });

    EXPECT_TRUE(this->transaction_block.on_transaction_resumed(EVSE_ID, ChargingStateEnum::Charging,
                                                               TriggerReasonEnum::TxResumed, std::nullopt));

    const TransactionEventRequest request = call.at(ocpp::CALL_PAYLOAD);
    EXPECT_EQ(request.offline, std::optional<bool>{true});
}

TEST_F(TransactionResumedTest, NoTxResumedIfEvseHasNoRestoredTransaction) {
    EXPECT_CALL(this->evse_manager.get_mock(EVSE_ID), resume_transaction(_)).WillOnce(Return(false));
    EXPECT_CALL(this->mock_dispatcher, dispatch_call(_, _)).Times(0);

    EXPECT_FALSE(this->transaction_block.on_transaction_resumed(EVSE_ID, ChargingStateEnum::Charging,
                                                                TriggerReasonEnum::TxResumed, std::nullopt));
}
