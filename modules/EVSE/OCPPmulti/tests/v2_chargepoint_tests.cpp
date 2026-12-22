// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "stubs/v2_chargepoint_stub.hpp"

#include <ModuleAdapterStub.hpp>
#include <v2_chargepoint.hpp>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <future>
#include <map>
#include <stdexcept>

namespace {

using namespace ocpp_multi;
using testing::_;
using testing::DoAll;
using testing::Eq;
using testing::NiceMock;
using testing::Return;
using testing::SaveArg;
using testing::Truly;

constexpr const char* TIMESTAMP = "2026-01-01T12:00:00.000Z";
constexpr std::int32_t EVSE_ID = 1;
constexpr std::int32_t CONNECTOR_ID = 1;
constexpr const char* SESSION_ID = "session-uuid-1";

// expose the protected test seams
struct TestChargePointV2 : public ChargePointV2 {
    using ChargePointV2::ChargePointV2;
    using ChargePointV2::configure_callbacks;
    using ChargePointV2::set_charge_point;
};

types::powermeter::Powermeter meter_value_wh(float energy_wh_import) {
    types::powermeter::Powermeter meter;
    meter.timestamp = TIMESTAMP;
    meter.energy_Wh_import.total = energy_wh_import;
    return meter;
}

std::optional<ocpp::v2::SampledValue> sampled_value_of(const ocpp::v2::MeterValue& meter_value,
                                                       ocpp::v2::MeasurandEnum measurand) {
    for (const auto& sampled_value : meter_value.sampledValue) {
        if (sampled_value.measurand == measurand) {
            return sampled_value;
        }
    }
    return std::nullopt;
}

types::authorization::ProvidedIdToken provided_id_token(const std::string& token,
                                                        const std::optional<std::string>& parent_token = std::nullopt,
                                                        const std::optional<std::int32_t>& request_id = std::nullopt) {
    types::authorization::ProvidedIdToken id_tag;
    id_tag.id_token = {token, types::authorization::IdTokenType::ISO14443};
    id_tag.authorization_type = types::authorization::AuthorizationType::RFID;
    if (parent_token) {
        id_tag.parent_id_token =
            types::authorization::IdToken{parent_token.value(), types::authorization::IdTokenType::ISO14443};
    }
    id_tag.request_id = request_id;
    return id_tag;
}

auto opt_token_eq(const std::string& expected) {
    return Truly([expected](const std::optional<ocpp::v2::IdToken>& token) {
        return token.has_value() && token->idToken.get() == expected;
    });
}

class ChargePointV2Test : public testing::Test {
protected:
    module::stub::QuietModuleAdapterStub m_adapter;
    Requirement m_requirement{"ocpp", 0};
    evse_securityIntf m_security{&m_adapter, m_requirement, "security", std::nullopt};
    NiceMock<stubs::GenericChargePointCallbacksMock> m_callbacks;
    TestChargePointV2 m_chargepoint{m_callbacks, m_security};
    NiceMock<stubs::Ocpp2ChargePointMock>* m_libocpp{nullptr}; // owned by m_chargepoint

    void SetUp() override {
        auto mock = std::make_unique<NiceMock<stubs::Ocpp2ChargePointMock>>();
        m_libocpp = mock.get();
        // libocpp knows the transaction of the EVSE
        ON_CALL(*m_libocpp, get_evse_transaction_id(EVSE_ID)).WillByDefault(Return("transaction-1"));
        m_chargepoint.set_charge_point(std::move(mock));
    }

    std::shared_ptr<module::TransactionData> make_transaction_data(ocpp::v2::TriggerReasonEnum trigger_reason,
                                                                   ocpp::v2::ChargingStateEnum charging_state) {
        auto transaction_data = std::make_shared<module::TransactionData>(
            CONNECTOR_ID, SESSION_ID, ocpp::DateTime(TIMESTAMP), trigger_reason, charging_state);
        ON_CALL(m_callbacks, transaction_data(EVSE_ID)).WillByDefault(Return(transaction_data));
        return transaction_data;
    }
};

// TransactionEvent(Started) carries token, group token, reservation and remote start id
TEST_F(ChargePointV2Test, transactionStartedReportsTokenData) {
    make_transaction_data(ocpp::v2::TriggerReasonEnum::CablePluggedIn, ocpp::v2::ChargingStateEnum::EVConnected);

    types::evse_manager::SessionEvent session_event;
    session_event.uuid = SESSION_ID;
    session_event.timestamp = TIMESTAMP;
    session_event.event = types::evse_manager::SessionEventEnum::TransactionStarted;
    session_event.connector_id = CONNECTOR_ID;
    types::evse_manager::TransactionStarted transaction_started;
    transaction_started.id_tag = provided_id_token("TOKEN123", "PARENT456", 77);
    transaction_started.meter_value = meter_value_wh(100.0F);
    transaction_started.reservation_id = 5;
    session_event.transaction_started = transaction_started;

    EXPECT_CALL(m_callbacks, transaction_event(EVSE_ID, module::TxEvent::AUTHORIZED))
        .WillOnce(Return(module::TxEventEffect::START_TRANSACTION));
    EXPECT_CALL(*m_libocpp, on_transaction_started(
                                EVSE_ID, CONNECTOR_ID, SESSION_ID, _, ocpp::v2::TriggerReasonEnum::Authorized, _,
                                opt_token_eq("TOKEN123"), opt_token_eq("PARENT456"), std::optional<std::int32_t>{5},
                                std::optional<std::int32_t>{77}, ocpp::v2::ChargingStateEnum::EVConnected));

    m_chargepoint.on_event_transaction_started(EVSE_ID, CONNECTOR_ID, session_event);
}

// TransactionEvent(Ended) reports the stop reason accumulated by the event handlers
TEST_F(ChargePointV2Test, transactionStopReportsAccumulatedStopReason) {
    make_transaction_data(ocpp::v2::TriggerReasonEnum::ChargingStateChanged, ocpp::v2::ChargingStateEnum::Charging);

    types::evse_manager::SessionEvent session_event;
    session_event.uuid = SESSION_ID;
    session_event.timestamp = TIMESTAMP;
    session_event.event = types::evse_manager::SessionEventEnum::ChargingPausedEV;
    session_event.connector_id = CONNECTOR_ID;
    session_event.charging_state_changed_event = types::evse_manager::ChargingStateChangedEvent{meter_value_wh(200.0F)};

    EXPECT_CALL(m_callbacks, transaction_event(EVSE_ID, module::TxEvent::ENERGY_TRANSFER_STOPPED))
        .WillOnce(Return(module::TxEventEffect::STOP_TRANSACTION));
    EXPECT_CALL(*m_libocpp, on_transaction_finished(EVSE_ID, _, _, ocpp::v2::ReasonEnum::StoppedByEV,
                                                    ocpp::v2::TriggerReasonEnum::ChargingStateChanged, _, _,
                                                    ocpp::v2::ChargingStateEnum::SuspendedEV, _));
    EXPECT_CALL(m_callbacks, transaction_reset(EVSE_ID));

    m_chargepoint.on_event_charging_paused_ev(EVSE_ID, CONNECTOR_ID, session_event);
}

// TransactionEvent(Ended) forwards the transaction-start signed meter value
TEST_F(ChargePointV2Test, transactionStopForwardsStartSignedMeterValue) {
    make_transaction_data(ocpp::v2::TriggerReasonEnum::ChargingStateChanged, ocpp::v2::ChargingStateEnum::Charging);

    types::units_signed::SignedMeterValue start_signed_meter_value;
    start_signed_meter_value.signed_meter_data = "START-OCMF-DATA";
    start_signed_meter_value.signing_method = "ECDSA";
    start_signed_meter_value.encoding_method = "OCMF";

    types::evse_manager::SessionEvent session_event;
    session_event.uuid = SESSION_ID;
    session_event.timestamp = TIMESTAMP;
    session_event.event = types::evse_manager::SessionEventEnum::TransactionFinished;
    session_event.connector_id = CONNECTOR_ID;
    types::evse_manager::TransactionFinished transaction_finished;
    transaction_finished.meter_value = meter_value_wh(300.0F);
    transaction_finished.reason = types::evse_manager::StopTransactionReason::EVDisconnected;
    transaction_finished.start_signed_meter_value = start_signed_meter_value;
    session_event.transaction_finished = transaction_finished;

    EXPECT_CALL(m_callbacks, transaction_event(EVSE_ID, module::TxEvent::EV_DISCONNECTED))
        .WillOnce(Return(module::TxEventEffect::STOP_TRANSACTION));
    EXPECT_CALL(m_callbacks, transaction_event(EVSE_ID, module::TxEvent::DEAUTHORIZED))
        .WillOnce(Return(module::TxEventEffect::NONE));
    EXPECT_CALL(*m_libocpp, on_transaction_finished(EVSE_ID, _, _, ocpp::v2::ReasonEnum::EVDisconnected, _, _, _,
                                                    ocpp::v2::ChargingStateEnum::Idle,
                                                    Truly([](const std::optional<ocpp::v2::SignedMeterValue>& value) {
                                                        return value.has_value() &&
                                                               value->signedMeterData.get() == "START-OCMF-DATA";
                                                    })));
    EXPECT_CALL(m_callbacks, transaction_reset(EVSE_ID));

    m_chargepoint.on_event_transaction_finished(EVSE_ID, CONNECTOR_ID, session_event);
}

types::evse_manager::SessionEvent deauthorized_event() {
    types::evse_manager::SessionEvent session_event;
    session_event.uuid = SESSION_ID;
    session_event.timestamp = TIMESTAMP;
    session_event.event = types::evse_manager::SessionEventEnum::Deauthorized;
    session_event.connector_id = CONNECTOR_ID;
    session_event.authorization_event = types::evse_manager::AuthorizationEvent{meter_value_wh(0.0F)};
    return session_event;
}

std::vector<ocpp::v2::GetVariableResult> ev_connection_timeout_result(const std::string& value) {
    ocpp::v2::GetVariableResult result;
    result.attributeStatus = ocpp::v2::GetVariableStatusEnum::Accepted;
    result.attributeValue = value;
    return {result};
}

// E03.FR.05: deauthorized with no EV once EVConnectionTimeOut elapsed ends the transaction with Timeout
TEST_F(ChargePointV2Test, deauthorisedAfterEvConnectTimeoutEndsWithTimeout) {
    make_transaction_data(ocpp::v2::TriggerReasonEnum::Authorized, ocpp::v2::ChargingStateEnum::Idle);
    ON_CALL(*m_libocpp, get_variables(_)).WillByDefault(Return(ev_connection_timeout_result("30")));

    EXPECT_CALL(m_callbacks, transaction_is_ev_connect_timeout(EVSE_ID, std::chrono::seconds(30)))
        .WillOnce(Return(true));
    EXPECT_CALL(m_callbacks, transaction_event(EVSE_ID, module::TxEvent::DEAUTHORIZED))
        .WillOnce(Return(module::TxEventEffect::STOP_TRANSACTION));
    EXPECT_CALL(*m_libocpp, on_transaction_finished(EVSE_ID, _, _, ocpp::v2::ReasonEnum::Timeout,
                                                    ocpp::v2::TriggerReasonEnum::EVConnectTimeout, _, _, _, _));
    EXPECT_CALL(m_callbacks, transaction_reset(EVSE_ID));

    m_chargepoint.on_event_deauthorised(EVSE_ID, CONNECTOR_ID, deauthorized_event());
}

// deauthorized before EVConnectionTimeOut elapsed ends the transaction with StopAuthorized
TEST_F(ChargePointV2Test, deauthorisedBeforeEvConnectTimeoutEndsWithStopAuthorized) {
    make_transaction_data(ocpp::v2::TriggerReasonEnum::Authorized, ocpp::v2::ChargingStateEnum::Idle);
    ON_CALL(*m_libocpp, get_variables(_)).WillByDefault(Return(ev_connection_timeout_result("30")));

    EXPECT_CALL(m_callbacks, transaction_is_ev_connect_timeout(EVSE_ID, std::chrono::seconds(30)))
        .WillOnce(Return(false));
    EXPECT_CALL(m_callbacks, transaction_event(EVSE_ID, module::TxEvent::DEAUTHORIZED))
        .WillOnce(Return(module::TxEventEffect::STOP_TRANSACTION));
    EXPECT_CALL(*m_libocpp, on_transaction_finished(EVSE_ID, _, _, ocpp::v2::ReasonEnum::Other,
                                                    ocpp::v2::TriggerReasonEnum::StopAuthorized, _, _, _, _));
    EXPECT_CALL(m_callbacks, transaction_reset(EVSE_ID));

    m_chargepoint.on_event_deauthorised(EVSE_ID, CONNECTOR_ID, deauthorized_event());
}

// deauthorized with no EV ends the transaction with StopAuthorized when EVConnectionTimeOut cannot be read
TEST_F(ChargePointV2Test, deauthorisedWithUnreadableEvConnectionTimeoutEndsWithStopAuthorized) {
    make_transaction_data(ocpp::v2::TriggerReasonEnum::Authorized, ocpp::v2::ChargingStateEnum::Idle);
    ON_CALL(*m_libocpp, get_variables(_)).WillByDefault(Return(std::vector<ocpp::v2::GetVariableResult>{}));

    EXPECT_CALL(m_callbacks, transaction_is_ev_connect_timeout(_, _)).Times(0);
    EXPECT_CALL(m_callbacks, transaction_event(EVSE_ID, module::TxEvent::DEAUTHORIZED))
        .WillOnce(Return(module::TxEventEffect::STOP_TRANSACTION));
    EXPECT_CALL(*m_libocpp, on_transaction_finished(EVSE_ID, _, _, ocpp::v2::ReasonEnum::Other,
                                                    ocpp::v2::TriggerReasonEnum::StopAuthorized, _, _, _, _));
    EXPECT_CALL(m_callbacks, transaction_reset(EVSE_ID));

    m_chargepoint.on_event_deauthorised(EVSE_ID, CONNECTOR_ID, deauthorized_event());
}

// RequestStartTransaction forwards the group id token to the token sink
TEST_F(ChargePointV2Test, remoteStartForwardsGroupIdToken) {
    auto callbacks = m_chargepoint.configure_callbacks();

    ocpp::v2::RequestStartTransactionRequest request;
    request.idToken.idToken = "TOKEN123";
    request.idToken.type = "ISO14443";
    request.groupIdToken = ocpp::v2::IdToken{};
    request.groupIdToken->idToken = "PARENT456";
    request.groupIdToken->type = "ISO14443";
    request.evseId = EVSE_ID;
    request.remoteStartId = 42;

    GenericChargePointCallbacks::IdToken provided;
    EXPECT_CALL(m_callbacks, cb_provide_token(_)).WillOnce(SaveArg<0>(&provided));

    ocpp::v2::RequestStartTransactionResponse response;
    response.status = ocpp::v2::RequestStartStopStatusEnum::Accepted;
    callbacks.remote_start_transaction_callback(request, true, response);

    EXPECT_EQ(provided.token.idToken.get(), "TOKEN123");
    EXPECT_FALSE(provided.prevalidated);
    ASSERT_TRUE(provided.group_id_token.has_value());
    EXPECT_EQ(provided.group_id_token->idToken.get(), "PARENT456");
    EXPECT_EQ(provided.evse_id, EVSE_ID);
    EXPECT_EQ(provided.request_id, 42);
}

// RequestStartTransaction is handed to the module for validation before it is accepted
TEST_F(ChargePointV2Test, remoteStartValidationForwardsRequestAndVerdict) {
    auto callbacks = m_chargepoint.configure_callbacks();
    ASSERT_TRUE(callbacks.validate_remote_start_callback.has_value());

    ocpp::v2::RequestStartTransactionRequest request;
    request.idToken.idToken = "TOKEN123";
    request.idToken.type = "ISO14443";
    request.groupIdToken = ocpp::v2::IdToken{};
    request.groupIdToken->idToken = "PARENT456";
    request.groupIdToken->type = "ISO14443";
    request.evseId = EVSE_ID;
    request.remoteStartId = 42;

    GenericChargePointCallbacks::RemoteStartRequest forwarded;
    GenericChargePointCallbacks::RemoteStartVerdict verdict;
    verdict.accepted = false;
    verdict.status_info = ocpp::v2::StatusInfo{};
    verdict.status_info->reasonCode = "SiteBusy";
    EXPECT_CALL(m_callbacks, cb_validate_remote_start(_)).WillOnce(DoAll(SaveArg<0>(&forwarded), Return(verdict)));
    EXPECT_CALL(m_callbacks, cb_provide_token(_)).Times(0);

    const auto result = callbacks.validate_remote_start_callback.value()(request);

    EXPECT_EQ(result.status, ocpp::v2::RequestStartStopStatusEnum::Rejected);
    ASSERT_TRUE(result.status_info.has_value());
    EXPECT_EQ(result.status_info->reasonCode.get(), "SiteBusy");
    EXPECT_EQ(forwarded.token.idToken.get(), "TOKEN123");
    ASSERT_TRUE(forwarded.group_id_token.has_value());
    EXPECT_EQ(forwarded.group_id_token->idToken.get(), "PARENT456");
    EXPECT_EQ(forwarded.evse_id, EVSE_ID);
    EXPECT_EQ(forwarded.remote_start_id, 42);
}

TEST_F(ChargePointV2Test, rejectedRemoteStartProvidesNoTokenAndIsReported) {
    auto callbacks = m_chargepoint.configure_callbacks();

    ocpp::v2::RequestStartTransactionResponse response;
    response.status = ocpp::v2::RequestStartStopStatusEnum::Rejected;
    response.statusInfo = ocpp::v2::StatusInfo{};
    response.statusInfo->reasonCode = "InternalError";
    std::optional<ocpp::v2::StatusInfo> reported;
    EXPECT_CALL(m_callbacks, cb_provide_token(_)).Times(0);
    EXPECT_CALL(m_callbacks, cb_remote_start_response(false, _)).WillOnce(SaveArg<1>(&reported));

    callbacks.remote_start_transaction_callback(ocpp::v2::RequestStartTransactionRequest{}, true, response);

    ASSERT_TRUE(reported.has_value());
    EXPECT_EQ(reported->reasonCode.get(), "InternalError");
}

TEST_F(ChargePointV2Test, acceptedRemoteStartIsReported) {
    auto callbacks = m_chargepoint.configure_callbacks();

    ocpp::v2::RequestStartTransactionResponse response;
    response.status = ocpp::v2::RequestStartStopStatusEnum::Accepted;
    EXPECT_CALL(m_callbacks, cb_provide_token(_));
    EXPECT_CALL(m_callbacks, cb_remote_start_response(true, _));

    callbacks.remote_start_transaction_callback(ocpp::v2::RequestStartTransactionRequest{}, true, response);
}

// The configure_network callback forwards slot and profile to the module callback sink and returns its future
TEST_F(ChargePointV2Test, configureNetworkCallbackForwardsToModuleCallbacks) {
    auto callbacks = m_chargepoint.configure_callbacks();
    ASSERT_TRUE(callbacks.configure_network_connection_profile_callback.has_value());

    std::promise<ocpp::ConfigNetworkResult> promise;
    ocpp::ConfigNetworkResult expected{};
    expected.success = true;
    expected.interface_address = "192.168.5.1";
    promise.set_value(expected);
    EXPECT_CALL(m_callbacks, cb_configure_network_connection_profile(5, _))
        .WillOnce(Return(testing::ByMove(promise.get_future())));

    ocpp::v2::NetworkConnectionProfile profile{};
    profile.ocppInterface = ocpp::v2::OCPPInterfaceEnum::Wired0;
    auto future = callbacks.configure_network_connection_profile_callback.value()(5, profile);

    ASSERT_EQ(future.wait_for(std::chrono::seconds(0)), std::future_status::ready);
    const auto result = future.get();
    EXPECT_TRUE(result.success);
    ASSERT_TRUE(result.interface_address.has_value());
    EXPECT_EQ(result.interface_address.value(), "192.168.5.1");
}

// SessionStarted(Authorized) creates transaction data with token, group token, reservation and remote start id
TEST_F(ChargePointV2Test, sessionStartedCreatesTransactionData) {
    types::evse_manager::SessionEvent session_event;
    session_event.uuid = SESSION_ID;
    session_event.timestamp = TIMESTAMP;
    session_event.event = types::evse_manager::SessionEventEnum::SessionStarted;
    session_event.connector_id = CONNECTOR_ID;
    types::evse_manager::SessionStarted session_started;
    session_started.reason = types::evse_manager::StartSessionReason::Authorized;
    session_started.meter_value = meter_value_wh(0.0F);
    session_started.id_tag = provided_id_token("TOKEN123", "PARENT456", 77);
    session_started.reservation_id = 5;
    session_event.session_started = session_started;

    std::shared_ptr<module::TransactionData> transaction_data;
    EXPECT_CALL(m_callbacks, transaction_add(EVSE_ID, _)).WillOnce(SaveArg<1>(&transaction_data));
    EXPECT_CALL(m_callbacks, transaction_event(EVSE_ID, module::TxEvent::AUTHORIZED))
        .WillOnce(Return(module::TxEventEffect::NONE));

    m_chargepoint.on_event_session_started(EVSE_ID, CONNECTOR_ID, session_event);

    ASSERT_NE(transaction_data, nullptr);
    EXPECT_EQ(transaction_data->session_id, SESSION_ID);
    EXPECT_EQ(transaction_data->connector_id, CONNECTOR_ID);
    ASSERT_TRUE(transaction_data->id_token.has_value());
    EXPECT_EQ(transaction_data->id_token->idToken.get(), "TOKEN123");
    ASSERT_TRUE(transaction_data->group_id_token.has_value());
    EXPECT_EQ(transaction_data->group_id_token->idToken.get(), "PARENT456");
    EXPECT_EQ(transaction_data->reservation_id, 5);
    EXPECT_EQ(transaction_data->remote_start_id, 77);
}

types::evse_manager::SessionEvent session_started_event(types::evse_manager::StartSessionReason reason,
                                                        const std::optional<std::int32_t>& reservation_id) {
    types::evse_manager::SessionEvent session_event;
    session_event.uuid = SESSION_ID;
    session_event.timestamp = TIMESTAMP;
    session_event.event = types::evse_manager::SessionEventEnum::SessionStarted;
    session_event.connector_id = CONNECTOR_ID;
    types::evse_manager::SessionStarted session_started;
    session_started.reason = reason;
    session_started.meter_value = meter_value_wh(0.0F);
    if (reason == types::evse_manager::StartSessionReason::Authorized) {
        session_started.id_tag = provided_id_token("TOKEN123");
    }
    session_started.reservation_id = reservation_id;
    session_event.session_started = session_started;
    return session_event;
}

// H03.FR.09/10: authorizing with the reserving token consumes the reservation; H01.FR.15: its id still reaches
// TransactionEvent(Started)
TEST_F(ChargePointV2Test, sessionStartedWithReservationClearsReservation) {
    std::shared_ptr<module::TransactionData> transaction_data;
    EXPECT_CALL(m_callbacks, transaction_add(EVSE_ID, _)).WillOnce(SaveArg<1>(&transaction_data));
    ON_CALL(m_callbacks, transaction_data(EVSE_ID)).WillByDefault([&transaction_data] { return transaction_data; });
    EXPECT_CALL(m_callbacks, transaction_event(EVSE_ID, module::TxEvent::AUTHORIZED))
        .WillOnce(Return(module::TxEventEffect::START_TRANSACTION));

    EXPECT_CALL(*m_libocpp, on_transaction_started(EVSE_ID, CONNECTOR_ID, SESSION_ID, _, _, _, _, _,
                                                   std::optional<std::int32_t>{5}, _, _));
    EXPECT_CALL(*m_libocpp, on_reservation_cleared(EVSE_ID, CONNECTOR_ID)).Times(1);

    m_chargepoint.on_event_session_started(
        EVSE_ID, CONNECTOR_ID, session_started_event(types::evse_manager::StartSessionReason::Authorized, 5));
}

TEST_F(ChargePointV2Test, sessionStartedWithoutReservationKeepsReservation) {
    ON_CALL(m_callbacks, transaction_event(EVSE_ID, _)).WillByDefault(Return(module::TxEventEffect::NONE));
    EXPECT_CALL(*m_libocpp, on_reservation_cleared(_, _)).Times(0);

    m_chargepoint.on_event_session_started(
        EVSE_ID, CONNECTOR_ID,
        session_started_event(types::evse_manager::StartSessionReason::Authorized, std::nullopt));
}

TEST_F(ChargePointV2Test, sessionStartedByPlugInKeepsReservation) {
    ON_CALL(m_callbacks, transaction_event(EVSE_ID, _)).WillByDefault(Return(module::TxEventEffect::NONE));
    EXPECT_CALL(*m_libocpp, on_reservation_cleared(_, _)).Times(0);

    m_chargepoint.on_event_session_started(
        EVSE_ID, CONNECTOR_ID, session_started_event(types::evse_manager::StartSessionReason::EVConnected, 5));
}

types::evse_manager::SessionEvent transaction_started_event(const std::optional<std::int32_t>& reservation_id) {
    types::evse_manager::SessionEvent session_event;
    session_event.uuid = SESSION_ID;
    session_event.timestamp = TIMESTAMP;
    session_event.event = types::evse_manager::SessionEventEnum::TransactionStarted;
    session_event.connector_id = CONNECTOR_ID;
    types::evse_manager::TransactionStarted transaction_started;
    transaction_started.id_tag = provided_id_token("TOKEN123");
    transaction_started.meter_value = meter_value_wh(0.0F);
    transaction_started.reservation_id = reservation_id;
    session_event.transaction_started = transaction_started;
    return session_event;
}

// H03.FR.09/10: the reserving token authorizing after plug-in consumes the reservation
TEST_F(ChargePointV2Test, transactionStartedWithReservationClearsReservation) {
    make_transaction_data(ocpp::v2::TriggerReasonEnum::CablePluggedIn, ocpp::v2::ChargingStateEnum::EVConnected);
    ON_CALL(m_callbacks, transaction_event(EVSE_ID, _)).WillByDefault(Return(module::TxEventEffect::NONE));
    EXPECT_CALL(*m_libocpp, on_reservation_cleared(EVSE_ID, CONNECTOR_ID)).Times(1);

    m_chargepoint.on_event_transaction_started(EVSE_ID, CONNECTOR_ID, transaction_started_event(5));
}

TEST_F(ChargePointV2Test, transactionStartedWithoutReservationKeepsReservation) {
    make_transaction_data(ocpp::v2::TriggerReasonEnum::CablePluggedIn, ocpp::v2::ChargingStateEnum::EVConnected);
    ON_CALL(m_callbacks, transaction_event(EVSE_ID, _)).WillByDefault(Return(module::TxEventEffect::NONE));
    EXPECT_CALL(*m_libocpp, on_reservation_cleared(_, _)).Times(0);

    m_chargepoint.on_event_transaction_started(EVSE_ID, CONNECTOR_ID, transaction_started_event(std::nullopt));
}

types::evse_manager::SessionEvent transaction_resumed_event(bool paused_by_evse = false) {
    auto session_event = transaction_started_event(std::nullopt);
    session_event.event = types::evse_manager::SessionEventEnum::TransactionResumed;
    const auto started = session_event.transaction_started.value();
    session_event.transaction_started.reset();
    types::evse_manager::TransactionResumed resumed;
    resumed.id_token_type = started.id_tag.id_token.type;
    resumed.authorization_type = started.id_tag.authorization_type;
    resumed.id_token_hash = "hash-of-token";
    resumed.parent_id_token_hash = "hash-of-parent";
    resumed.start_meter_value = started.meter_value;
    resumed.paused_by_evse = paused_by_evse;
    session_event.transaction_resumed = resumed;
    return session_event;
}

ocpp::v2::RestoredTransaction restored_transaction(std::optional<ocpp::v2::ChargingStateEnum> charging_state,
                                                   const std::string& transaction_id = SESSION_ID) {
    ocpp::v2::RestoredTransaction restored;
    restored.evse_id = EVSE_ID;
    restored.connector_id = CONNECTOR_ID;
    restored.transaction_id = transaction_id;
    restored.charging_state = charging_state;
    return restored;
}

types::units_signed::SignedMeterValue signed_meter_value(const std::string& data) {
    types::units_signed::SignedMeterValue value;
    value.signed_meter_data = data;
    value.signing_method = "ECDSA";
    value.encoding_method = "OCMF";
    return value;
}

// The transaction restored at startup continues: the EV is connected and authorised again, without a new start
TEST_F(ChargePointV2Test, transactionResumedRestoresConnectedAndAuthorized) {
    auto transaction_data =
        make_transaction_data(ocpp::v2::TriggerReasonEnum::TxResumed, ocpp::v2::ChargingStateEnum::Idle);
    transaction_data->started = true;

    EXPECT_CALL(m_callbacks, transaction_event(EVSE_ID, module::TxEvent::EV_CONNECTED))
        .WillOnce(Return(module::TxEventEffect::NONE));
    EXPECT_CALL(m_callbacks, transaction_event(EVSE_ID, module::TxEvent::AUTHORIZED))
        .WillOnce(Return(module::TxEventEffect::NONE));
    EXPECT_CALL(*m_libocpp, on_transaction_started(_, _, _, _, _, _, _, _, _, _, _)).Times(0);
    EXPECT_CALL(*m_libocpp, on_session_started(EVSE_ID, CONNECTOR_ID)).Times(1);
    EXPECT_CALL(*m_libocpp, on_transaction_resumed(EVSE_ID, ocpp::v2::ChargingStateEnum::EVConnected,
                                                   ocpp::v2::TriggerReasonEnum::TxResumed, _))
        .WillOnce(Return(true));

    m_chargepoint.on_event_transaction_resumed(EVSE_ID, CONNECTOR_ID, transaction_resumed_event());

    EXPECT_TRUE(transaction_data->started);
    EXPECT_EQ(transaction_data->charging_state, ocpp::v2::ChargingStateEnum::EVConnected);
    // the token was sent with the start of the transaction, a resumed transaction has no value to report
    EXPECT_FALSE(transaction_data->id_token.has_value());
    EXPECT_FALSE(transaction_data->group_id_token.has_value());
}

// Without the data of SessionResumed there is no OCPP transaction to continue
TEST_F(ChargePointV2Test, transactionResumedWithoutTransactionDataStartsNothing) {
    ON_CALL(m_callbacks, transaction_data(EVSE_ID)).WillByDefault(Return(nullptr));
    EXPECT_CALL(*m_libocpp, on_transaction_started(_, _, _, _, _, _, _, _, _, _, _)).Times(0);
    EXPECT_CALL(*m_libocpp, on_session_started(EVSE_ID, CONNECTOR_ID)).Times(1);

    m_chargepoint.on_event_transaction_resumed(EVSE_ID, CONNECTOR_ID, transaction_resumed_event());
}

// libocpp did not keep the transaction over the restart, so the CSMS would not learn about the energy transfer
TEST_F(ChargePointV2Test, transactionResumedUnknownToOcppIsStopped) {
    auto transaction_data =
        make_transaction_data(ocpp::v2::TriggerReasonEnum::TxResumed, ocpp::v2::ChargingStateEnum::Idle);
    transaction_data->started = true;
    ON_CALL(*m_libocpp, get_evse_transaction_id(EVSE_ID)).WillByDefault(Return(std::nullopt));

    EXPECT_CALL(*m_libocpp, on_session_started(EVSE_ID, CONNECTOR_ID)).Times(1);
    EXPECT_CALL(m_callbacks, cb_stop_transaction(EVSE_ID, types::evse_manager::StopTransactionReason::PowerLoss))
        .WillOnce(Return(ocpp::v2::RequestStartStopStatusEnum::Accepted));
    EXPECT_CALL(*m_libocpp, on_transaction_resumed(_, _, _, _)).Times(0);
    EXPECT_CALL(*m_libocpp, on_charging_state_changed(_, _, _)).Times(0);

    m_chargepoint.on_event_transaction_resumed(EVSE_ID, CONNECTOR_ID, transaction_resumed_event());
}

void answer_variables(stubs::Ocpp2ChargePointMock& libocpp, const std::map<std::string, std::string>& values) {
    ON_CALL(libocpp, get_variables(_)).WillByDefault([values](const std::vector<ocpp::v2::GetVariableData>& requests) {
        std::vector<ocpp::v2::GetVariableResult> results;
        for (const auto& request : requests) {
            ocpp::v2::GetVariableResult result;
            result.component = request.component;
            result.variable = request.variable;
            const auto value = values.find(request.variable.name.get());
            if (value == values.end()) {
                result.attributeStatus = ocpp::v2::GetVariableStatusEnum::UnknownVariable;
            } else {
                result.attributeStatus = ocpp::v2::GetVariableStatusEnum::Accepted;
                result.attributeValue = value->second;
            }
            results.push_back(result);
        }
        return results;
    });
}

// B13.FR.30, E17.FR.14: OCPP 2.1 reports the resumed transaction with TxResumed, even without a state change.
// B13.FR.25, E17.FR.12: EvseManager resumes it paused if energy transfer may not continue, OCPP does not pause it.
TEST_F(ChargePointV2Test, transactionResumedWithResumptionTimeoutReportsTxResumed) {
    answer_variables(*m_libocpp, {{"ResumptionTimeout", "60"}});
    ON_CALL(*m_libocpp, get_restored_transactions())
        .WillByDefault(Return(std::vector{restored_transaction(ocpp::v2::ChargingStateEnum::Charging)}));
    auto transaction_data =
        make_transaction_data(ocpp::v2::TriggerReasonEnum::TxResumed, ocpp::v2::ChargingStateEnum::EVConnected);
    transaction_data->started = true;

    EXPECT_CALL(*m_libocpp, on_transaction_resumed(EVSE_ID, ocpp::v2::ChargingStateEnum::SuspendedEVSE,
                                                   ocpp::v2::TriggerReasonEnum::TxResumed, Eq(std::nullopt)))
        .WillOnce(Return(true));
    EXPECT_CALL(*m_libocpp, on_charging_state_changed(_, _, _)).Times(0);
    EXPECT_CALL(m_callbacks, cb_pause_charging(_)).Times(0);

    m_chargepoint.on_event_transaction_resumed(EVSE_ID, CONNECTOR_ID, transaction_resumed_event(true));

    EXPECT_EQ(transaction_data->trigger_reason, ocpp::v2::TriggerReasonEnum::TxResumed);
    EXPECT_EQ(transaction_data->charging_state, ocpp::v2::ChargingStateEnum::SuspendedEVSE);
}

TEST_F(ChargePointV2Test, transactionResumedWithEnergyTransferKeepsTheRestoredChargingState) {
    answer_variables(*m_libocpp, {{"ResumptionTimeout", "60"}, {"AllowEnergyTransferResumption", "true"}});
    ON_CALL(*m_libocpp, get_restored_transactions())
        .WillByDefault(Return(std::vector{restored_transaction(ocpp::v2::ChargingStateEnum::Charging)}));
    auto transaction_data =
        make_transaction_data(ocpp::v2::TriggerReasonEnum::TxResumed, ocpp::v2::ChargingStateEnum::EVConnected);
    transaction_data->started = true;

    EXPECT_CALL(*m_libocpp, on_transaction_resumed(EVSE_ID, ocpp::v2::ChargingStateEnum::Charging,
                                                   ocpp::v2::TriggerReasonEnum::TxResumed, _))
        .WillOnce(Return(true));
    EXPECT_CALL(m_callbacks, cb_pause_charging(_)).Times(0);

    m_chargepoint.on_event_transaction_resumed(EVSE_ID, CONNECTOR_ID, transaction_resumed_event());
}

// OCPP 2.0.1 has no TxResumed: the transaction continues as EVConnected, so that the CSMS sees the charging state
// changes that follow. The charging state change resumes the restored transaction in libocpp.
TEST_F(ChargePointV2Test, transactionResumedWithOcpp201ConnectionSendsNoTxResumed) {
    answer_variables(*m_libocpp, {{"ResumptionTimeout", "60"}, {"SupportedOcppVersions", "ocpp2.0.1,ocpp2.1"}});
    auto callbacks = m_chargepoint.configure_callbacks();
    ASSERT_TRUE(callbacks.connection_state_changed_callback.has_value());
    callbacks.connection_state_changed_callback.value()(true, 1, {}, ocpp::OcppProtocolVersion::v201);
    ON_CALL(*m_libocpp, get_restored_transactions())
        .WillByDefault(Return(std::vector{restored_transaction(ocpp::v2::ChargingStateEnum::Charging)}));
    auto transaction_data =
        make_transaction_data(ocpp::v2::TriggerReasonEnum::TxResumed, ocpp::v2::ChargingStateEnum::Idle);
    transaction_data->started = true;

    EXPECT_CALL(*m_libocpp, on_transaction_resumed(_, _, _, _)).Times(0);
    EXPECT_CALL(*m_libocpp, on_charging_state_changed(EVSE_ID, ocpp::v2::ChargingStateEnum::EVConnected,
                                                      ocpp::v2::TriggerReasonEnum::CablePluggedIn))
        .Times(1);

    m_chargepoint.on_event_transaction_resumed(EVSE_ID, CONNECTOR_ID, transaction_resumed_event());
}

// E17: the signed records of the interrupted part are sent with TxResumed, with the reading after the restart
TEST_F(ChargePointV2Test, transactionResumedSendsTheSignedRecordsOfTheInterruptedPart) {
    answer_variables(*m_libocpp, {{"ResumptionTimeout", "60"}});
    auto transaction_data =
        make_transaction_data(ocpp::v2::TriggerReasonEnum::TxResumed, ocpp::v2::ChargingStateEnum::EVConnected);
    transaction_data->started = true;
    m_chargepoint.on_meter_value(EVSE_ID, std::nullopt, meter_value_wh(1234.0F));
    auto session_event = transaction_resumed_event();
    session_event.transaction_resumed->interrupted_start_signed_meter_value = signed_meter_value("START");
    session_event.transaction_resumed->interrupted_signed_meter_value = signed_meter_value("INTERRUPTED");

    std::optional<ocpp::v2::MeterValue> signed_values;
    EXPECT_CALL(*m_libocpp, on_transaction_resumed(EVSE_ID, _, ocpp::v2::TriggerReasonEnum::TxResumed, _))
        .WillOnce(DoAll(SaveArg<3>(&signed_values), Return(true)));

    m_chargepoint.on_event_transaction_resumed(EVSE_ID, CONNECTOR_ID, session_event);

    ASSERT_TRUE(signed_values.has_value());
    ASSERT_EQ(signed_values->sampledValue.size(), 2);
    EXPECT_EQ(signed_values->sampledValue.at(0).context, ocpp::v2::ReadingContextEnum::Transaction_Begin);
    EXPECT_EQ(signed_values->sampledValue.at(0).signedMeterValue->signedMeterData.get(), "START");
    EXPECT_EQ(signed_values->sampledValue.at(1).context, ocpp::v2::ReadingContextEnum::Interruption_Begin);
    EXPECT_EQ(signed_values->sampledValue.at(1).signedMeterValue->signedMeterData.get(), "INTERRUPTED");
    EXPECT_FLOAT_EQ(signed_values->sampledValue.at(1).value, 1234.0F);
}

// Without a reading of the meter the records have no value to go with, TxResumed is sent without them
TEST_F(ChargePointV2Test, transactionResumedWithoutMeterValueSendsNoSignedRecords) {
    answer_variables(*m_libocpp, {{"ResumptionTimeout", "60"}});
    auto transaction_data =
        make_transaction_data(ocpp::v2::TriggerReasonEnum::TxResumed, ocpp::v2::ChargingStateEnum::EVConnected);
    transaction_data->started = true;
    auto session_event = transaction_resumed_event();
    session_event.transaction_resumed->interrupted_signed_meter_value = signed_meter_value("INTERRUPTED");

    EXPECT_CALL(*m_libocpp, on_transaction_resumed(EVSE_ID, _, _, Eq(std::nullopt))).WillOnce(Return(true));

    m_chargepoint.on_event_transaction_resumed(EVSE_ID, CONNECTOR_ID, session_event);
}

types::evse_manager::SessionEvent transaction_finished_event(types::evse_manager::StopTransactionReason reason,
                                                             const std::string& meter_timestamp) {
    types::evse_manager::SessionEvent session_event;
    session_event.uuid = SESSION_ID;
    session_event.timestamp = TIMESTAMP;
    session_event.event = types::evse_manager::SessionEventEnum::TransactionFinished;
    session_event.connector_id = CONNECTOR_ID;
    types::evse_manager::TransactionFinished transaction_finished;
    transaction_finished.meter_value = meter_value_wh(300.0F);
    transaction_finished.meter_value.timestamp = meter_timestamp;
    transaction_finished.reason = reason;
    session_event.transaction_finished = transaction_finished;
    return session_event;
}

// E17.FR.22: EvseManager ends a transaction it does not resume with the time it was last alive. A restart the
// station caused, here by its watchdog, ends it with Reboot.
TEST_F(ChargePointV2Test, restoredTransactionEndsWithAbnormalConditionAndTheReasonOfTheRestart) {
    m_chargepoint.start(ocpp::v2::BootReasonEnum::Watchdog, {}, true);
    ON_CALL(*m_libocpp, get_restored_transactions())
        .WillByDefault(Return(std::vector{restored_transaction(ocpp::v2::ChargingStateEnum::Charging)}));
    make_transaction_data(ocpp::v2::TriggerReasonEnum::TxResumed, ocpp::v2::ChargingStateEnum::Charging);
    EXPECT_CALL(m_callbacks, transaction_event(EVSE_ID, _)).WillRepeatedly(Return(module::TxEventEffect::NONE));
    EXPECT_CALL(m_callbacks, transaction_event(EVSE_ID, module::TxEvent::DEAUTHORIZED))
        .WillOnce(Return(module::TxEventEffect::STOP_TRANSACTION));

    ocpp::v2::MeterValue end_value;
    EXPECT_CALL(*m_libocpp, on_transaction_finished(EVSE_ID, ocpp::DateTime(TIMESTAMP), _, ocpp::v2::ReasonEnum::Reboot,
                                                    ocpp::v2::TriggerReasonEnum::AbnormalCondition, _, _, _, _))
        .WillOnce(SaveArg<2>(&end_value));
    EXPECT_CALL(m_callbacks, transaction_reset(EVSE_ID));

    m_chargepoint.on_event_transaction_finished(
        EVSE_ID, CONNECTOR_ID,
        transaction_finished_event(types::evse_manager::StopTransactionReason::PowerLoss, "2026-01-01T12:05:00.000Z"));

    EXPECT_EQ(end_value.timestamp, ocpp::DateTime(TIMESTAMP));
    const auto energy = sampled_value_of(end_value, ocpp::v2::MeasurandEnum::Energy_Active_Import_Register);
    ASSERT_TRUE(energy.has_value());
    EXPECT_FLOAT_EQ(energy->value, 300.0F);
    EXPECT_EQ(energy->context, ocpp::v2::ReadingContextEnum::Transaction_End);
}

// A Reset Immediate (B12) can restart the station before the transaction it stops has ended
TEST_F(ChargePointV2Test, restoredTransactionWithARequestedStopKeepsReasonAndTrigger) {
    m_chargepoint.start(ocpp::v2::BootReasonEnum::RemoteReset, {}, true);
    ON_CALL(*m_libocpp, get_restored_transactions())
        .WillByDefault(Return(std::vector{restored_transaction(ocpp::v2::ChargingStateEnum::Charging)}));
    make_transaction_data(ocpp::v2::TriggerReasonEnum::TxResumed, ocpp::v2::ChargingStateEnum::Charging);
    EXPECT_CALL(m_callbacks, transaction_event(EVSE_ID, _)).WillRepeatedly(Return(module::TxEventEffect::NONE));
    EXPECT_CALL(m_callbacks, transaction_event(EVSE_ID, module::TxEvent::IMMEDIATE_RESET))
        .WillOnce(Return(module::TxEventEffect::STOP_TRANSACTION));

    EXPECT_CALL(*m_libocpp,
                on_transaction_finished(EVSE_ID, ocpp::DateTime(TIMESTAMP), _, ocpp::v2::ReasonEnum::ImmediateReset,
                                        ocpp::v2::TriggerReasonEnum::ResetCommand, _, _, _, _));

    m_chargepoint.on_event_transaction_finished(
        EVSE_ID, CONNECTOR_ID,
        transaction_finished_event(types::evse_manager::StopTransactionReason::HardReset, TIMESTAMP));
}

// The meter did not report after the restart yet: no value is better than a made up one
TEST_F(ChargePointV2Test, restoredTransactionWithoutReadingEndsWithoutMeterValue) {
    m_chargepoint.start(ocpp::v2::BootReasonEnum::PowerUp, {}, true);
    ON_CALL(*m_libocpp, get_restored_transactions())
        .WillByDefault(Return(std::vector{restored_transaction(ocpp::v2::ChargingStateEnum::Charging)}));
    make_transaction_data(ocpp::v2::TriggerReasonEnum::TxResumed, ocpp::v2::ChargingStateEnum::Charging);
    EXPECT_CALL(m_callbacks, transaction_event(EVSE_ID, _)).WillRepeatedly(Return(module::TxEventEffect::NONE));
    EXPECT_CALL(m_callbacks, transaction_event(EVSE_ID, module::TxEvent::DEAUTHORIZED))
        .WillOnce(Return(module::TxEventEffect::STOP_TRANSACTION));

    ocpp::v2::MeterValue end_value;
    EXPECT_CALL(*m_libocpp, on_transaction_finished(EVSE_ID, _, _, ocpp::v2::ReasonEnum::PowerLoss,
                                                    ocpp::v2::TriggerReasonEnum::AbnormalCondition, _, _, _, _))
        .WillOnce(SaveArg<2>(&end_value));

    m_chargepoint.on_event_transaction_finished(
        EVSE_ID, CONNECTOR_ID, transaction_finished_event(types::evse_manager::StopTransactionReason::PowerLoss, ""));

    EXPECT_TRUE(end_value.sampledValue.empty());
}

// Without a restored transaction the stop reason and the trigger stay, e.g. after a Reset (B11)
TEST_F(ChargePointV2Test, transactionEndWithoutRestartKeepsReasonAndTrigger) {
    m_chargepoint.start(ocpp::v2::BootReasonEnum::Watchdog, {}, true);
    make_transaction_data(ocpp::v2::TriggerReasonEnum::ChargingStateChanged, ocpp::v2::ChargingStateEnum::Charging);
    EXPECT_CALL(m_callbacks, transaction_event(EVSE_ID, _)).WillRepeatedly(Return(module::TxEventEffect::NONE));
    EXPECT_CALL(m_callbacks, transaction_event(EVSE_ID, module::TxEvent::DEAUTHORIZED))
        .WillOnce(Return(module::TxEventEffect::STOP_TRANSACTION));

    EXPECT_CALL(*m_libocpp, on_transaction_finished(EVSE_ID, _, _, ocpp::v2::ReasonEnum::Reboot,
                                                    ocpp::v2::TriggerReasonEnum::ResetCommand, _, _, _, _));

    m_chargepoint.on_event_transaction_finished(
        EVSE_ID, CONNECTOR_ID,
        transaction_finished_event(types::evse_manager::StopTransactionReason::Reboot, TIMESTAMP));
}

// A restored transaction EvseManager did not report is ended once the events from before the start are processed
TEST_F(ChargePointV2Test, startupEndsRestoredTransactionsEvseManagerDidNotReport) {
    m_chargepoint.start(ocpp::v2::BootReasonEnum::PowerUp, {}, true);
    ON_CALL(*m_libocpp, get_restored_transactions())
        .WillByDefault(Return(std::vector{restored_transaction(ocpp::v2::ChargingStateEnum::Charging)}));
    ON_CALL(m_callbacks, transaction_data(EVSE_ID)).WillByDefault(Return(nullptr));

    ocpp::v2::MeterValue end_value;
    EXPECT_CALL(*m_libocpp,
                on_transaction_finished(EVSE_ID, _, _, ocpp::v2::ReasonEnum::PowerLoss,
                                        ocpp::v2::TriggerReasonEnum::AbnormalCondition, Eq(std::nullopt),
                                        Eq(std::nullopt), ocpp::v2::ChargingStateEnum::Idle, Eq(std::nullopt)))
        .WillOnce(SaveArg<2>(&end_value));

    m_chargepoint.on_startup_session_events_processed();

    EXPECT_TRUE(end_value.sampledValue.empty());
}

TEST_F(ChargePointV2Test, startupKeepsRestoredTransactionsEvseManagerReported) {
    ON_CALL(*m_libocpp, get_restored_transactions())
        .WillByDefault(Return(std::vector{restored_transaction(ocpp::v2::ChargingStateEnum::Charging)}));
    make_transaction_data(ocpp::v2::TriggerReasonEnum::TxResumed, ocpp::v2::ChargingStateEnum::Idle);

    EXPECT_CALL(*m_libocpp, on_transaction_finished(_, _, _, _, _, _, _, _, _)).Times(0);

    m_chargepoint.on_startup_session_events_processed();
}

// EvseManager reported a different session on the EVSE, the restored transaction can not continue
TEST_F(ChargePointV2Test, startupEndsRestoredTransactionOfAnotherSession) {
    m_chargepoint.start(ocpp::v2::BootReasonEnum::RemoteReset, {}, true);
    ON_CALL(*m_libocpp, get_restored_transactions())
        .WillByDefault(
            Return(std::vector{restored_transaction(ocpp::v2::ChargingStateEnum::Charging, "other-session")}));
    make_transaction_data(ocpp::v2::TriggerReasonEnum::TxResumed, ocpp::v2::ChargingStateEnum::Idle);

    EXPECT_CALL(*m_libocpp, on_transaction_finished(EVSE_ID, _, _, ocpp::v2::ReasonEnum::Reboot,
                                                    ocpp::v2::TriggerReasonEnum::AbnormalCondition, _, _, _, _));

    m_chargepoint.on_startup_session_events_processed();
}

// EvseManager has no record of the restored transaction and the next session starts before OCPP does
TEST_F(ChargePointV2Test, newTransactionEndsTheRestoredOneFirst) {
    m_chargepoint.start(ocpp::v2::BootReasonEnum::PowerUp, {}, true);
    ON_CALL(*m_libocpp, get_restored_transactions())
        .WillByDefault(
            Return(std::vector{restored_transaction(ocpp::v2::ChargingStateEnum::Charging, "other-session")}));
    make_transaction_data(ocpp::v2::TriggerReasonEnum::CablePluggedIn, ocpp::v2::ChargingStateEnum::EVConnected);
    EXPECT_CALL(m_callbacks, transaction_event(EVSE_ID, module::TxEvent::AUTHORIZED))
        .WillRepeatedly(Return(module::TxEventEffect::START_TRANSACTION));

    testing::InSequence sequence;
    EXPECT_CALL(*m_libocpp, on_transaction_finished(EVSE_ID, _, _, ocpp::v2::ReasonEnum::PowerLoss,
                                                    ocpp::v2::TriggerReasonEnum::AbnormalCondition, _, _, _, _));
    EXPECT_CALL(*m_libocpp, on_transaction_started(EVSE_ID, _, _, _, _, _, _, _, _, _, _));

    m_chargepoint.on_event_transaction_started(EVSE_ID, CONNECTOR_ID, transaction_started_event(std::nullopt));
}

// e.g. the EVSE was removed from the configuration; libocpp still knows the transaction
TEST_F(ChargePointV2Test, startupEndsRestoredTransactionOfAnUnknownEvse) {
    ON_CALL(*m_libocpp, get_restored_transactions())
        .WillByDefault(Return(std::vector{restored_transaction(ocpp::v2::ChargingStateEnum::Charging)}));
    ON_CALL(m_callbacks, transaction_data(EVSE_ID))
        .WillByDefault([](std::int32_t) -> std::shared_ptr<module::TransactionData> {
            throw std::out_of_range("invalid evse_id");
        });

    EXPECT_CALL(*m_libocpp, on_transaction_finished(EVSE_ID, _, _, _, _, _, _, _, _));

    m_chargepoint.on_startup_session_events_processed();
}

// E17: EvseManager decides on its own at the next startup, before the CSMS is connected, so it holds the policy
TEST_F(ChargePointV2Test, startSendsTheResumptionPolicyWithAnySupportedVersion) {
    for (const std::string supported : {"ocpp2.0.1", "ocpp2.1", "ocpp2.0.1,ocpp2.1"}) {
        answer_variables(*m_libocpp, {{"ResumptionTimeout", "60"},
                                      {"AllowEnergyTransferResumption", "false"},
                                      {"EnergyTransferResumptionRandomRange", "10"},
                                      {"SupportedOcppVersions", supported}});
        EXPECT_CALL(m_callbacks, cb_transaction_resumption_policy(Eq(resume_policy::resumption_policy(60, false, 10))))
            .Times(1);
        m_chargepoint.start(ocpp::v2::BootReasonEnum::PowerUp, {}, true);
        testing::Mock::VerifyAndClearExpectations(&m_callbacks);
    }
}

// InternalCtrlr.ResumeTransactionsOnBoot is deprecated and has no effect
TEST_F(ChargePointV2Test, startWithoutResumptionTimeoutForbidsResumption) {
    answer_variables(*m_libocpp, {{"ResumeTransactionsOnBoot", "true"}});
    EXPECT_CALL(m_callbacks, cb_transaction_resumption_policy(Eq(resume_policy::resumption_policy(0, false, 0))))
        .Times(1);
    m_chargepoint.start(ocpp::v2::BootReasonEnum::PowerUp, {}, true);
}

TEST_F(ChargePointV2Test, connectionSendsTheSamePolicyWithAnyVersion) {
    answer_variables(*m_libocpp, {{"ResumptionTimeout", "60"}, {"AllowEnergyTransferResumption", "true"}});
    auto callbacks = m_chargepoint.configure_callbacks();
    ASSERT_TRUE(callbacks.connection_state_changed_callback.has_value());
    auto& connection_state_changed = callbacks.connection_state_changed_callback.value();

    for (const auto version : {ocpp::OcppProtocolVersion::v21, ocpp::OcppProtocolVersion::v201}) {
        EXPECT_CALL(m_callbacks, cb_transaction_resumption_policy(Eq(resume_policy::resumption_policy(60, true, 0))))
            .Times(1);
        connection_state_changed(true, 1, {}, version);
        testing::Mock::VerifyAndClearExpectations(&m_callbacks);

        EXPECT_CALL(m_callbacks, cb_transaction_resumption_policy(_)).Times(0);
        connection_state_changed(false, 1, {}, version);
        testing::Mock::VerifyAndClearExpectations(&m_callbacks);
    }
}

TEST_F(ChargePointV2Test, resumptionVariableChangeSendsThePolicy) {
    answer_variables(*m_libocpp, {{"ResumptionTimeout", "120"},
                                  {"AllowEnergyTransferResumption", "true"},
                                  {"SupportedOcppVersions", "ocpp2.1"}});
    auto callbacks = m_chargepoint.configure_callbacks();
    ASSERT_TRUE(callbacks.variable_changed_callback.has_value());

    using namespace ocpp::v2::ControllerComponentVariables;
    for (const auto& component_variable :
         {TxResumptionTimeout, TxAllowEnergyTransferResumption, TxEnergyTransferResumptionRandomRange}) {
        ocpp::v2::SetVariableData data;
        data.component = component_variable.component;
        data.variable = component_variable.variable.value();
        data.attributeValue = "120";
        EXPECT_CALL(m_callbacks, cb_variable_set(_)).Times(1);
        EXPECT_CALL(m_callbacks, cb_transaction_resumption_policy(Eq(resume_policy::resumption_policy(120, true, 0))))
            .Times(1);
        callbacks.variable_changed_callback.value()(data);
        testing::Mock::VerifyAndClearExpectations(&m_callbacks);
    }
}

TEST_F(ChargePointV2Test, otherVariableChangeSendsNoPolicy) {
    auto callbacks = m_chargepoint.configure_callbacks();
    ASSERT_TRUE(callbacks.variable_changed_callback.has_value());
    ocpp::v2::SetVariableData data;
    data.component = ocpp::v2::ControllerComponents::TxCtrlr;
    data.variable.name = "EVConnectionTimeOut";
    data.attributeValue = "30";
    EXPECT_CALL(m_callbacks, cb_variable_set(_)).Times(1);
    EXPECT_CALL(m_callbacks, cb_transaction_resumption_policy(_)).Times(0);
    callbacks.variable_changed_callback.value()(data);
}

// B13: the reset waits at most as long as the CSMS may take to answer for the pauses to be acknowledged
TEST_F(ChargePointV2Test, resetWithResumptionPassesTheMessageTimeout) {
    answer_variables(
        *m_libocpp, {{"ResumptionTimeout", "60"}, {"AllowEnergyTransferResumption", "true"}, {"MessageTimeout", "45"}});
    auto callbacks = m_chargepoint.configure_callbacks();

    std::optional<GenericChargePointCallbacks::TransactionResumption> resumption;
    EXPECT_CALL(m_callbacks, cb_reset(Eq(std::nullopt), GenericChargePointCallbacks::ResetType::ImmediateAndResume, _))
        .WillOnce(SaveArg<2>(&resumption));
    callbacks.reset_callback(std::nullopt, ocpp::v2::ResetEnum::ImmediateAndResume);

    ASSERT_TRUE(resumption.has_value());
    EXPECT_TRUE(resumption->allow_energy_transfer);
    EXPECT_EQ(resumption->message_timeout, std::chrono::seconds(45));
}

TEST_F(ChargePointV2Test, resetWithoutResumptionKeepsNothing) {
    auto callbacks = m_chargepoint.configure_callbacks();
    EXPECT_CALL(m_callbacks,
                cb_reset(Eq(std::nullopt), GenericChargePointCallbacks::ResetType::Immediate, Eq(std::nullopt)));
    callbacks.reset_callback(std::nullopt, ocpp::v2::ResetEnum::Immediate);
}

TEST_F(ChargePointV2Test, pendingTransactionMessagesComeFromLibocpp) {
    EXPECT_CALL(*m_libocpp, has_pending_transaction_messages()).WillOnce(Return(true)).WillOnce(Return(false));
    EXPECT_TRUE(m_chargepoint.has_pending_transaction_messages());
    EXPECT_FALSE(m_chargepoint.has_pending_transaction_messages());
}

// a registered variable listener receives changes reported by libocpp
TEST_F(ChargePointV2Test, variableListenerForwardsChanges) {
    stubs::Ocpp2ChargePointMock::variable_listener_t libocpp_listener;
    EXPECT_CALL(*m_libocpp, register_variable_listener(_))
        .WillOnce([&libocpp_listener](stubs::Ocpp2ChargePointMock::variable_listener_t&& listener) {
            libocpp_listener = std::move(listener);
        });

    std::optional<std::string> reported_value;
    m_chargepoint.register_variable_listener({"TxCtrlr"}, {"EVConnectionTimeOut"},
                                             [&reported_value](const ocpp::v2::Component&, const ocpp::v2::Variable&,
                                                               const std::string& value) { reported_value = value; });

    ASSERT_TRUE(libocpp_listener);
    libocpp_listener({}, {"TxCtrlr"}, {"EVConnectionTimeOut"}, {}, {}, "30", "60");

    ASSERT_TRUE(reported_value.has_value());
    EXPECT_EQ(reported_value.value(), "60");
}

TEST_F(ChargePointV2Test, variableListenerMasksWriteOnlyValues) {
    stubs::Ocpp2ChargePointMock::variable_listener_t libocpp_listener;
    EXPECT_CALL(*m_libocpp, register_variable_listener(_))
        .WillOnce([&libocpp_listener](stubs::Ocpp2ChargePointMock::variable_listener_t&& listener) {
            libocpp_listener = std::move(listener);
        });

    std::optional<std::string> reported_value;
    m_chargepoint.register_variable_listener({"SecurityCtrlr"}, {"BasicAuthPassword"},
                                             [&reported_value](const ocpp::v2::Component&, const ocpp::v2::Variable&,
                                                               const std::string& value) { reported_value = value; });

    ASSERT_TRUE(libocpp_listener);
    ocpp::v2::VariableAttribute attribute;
    attribute.mutability = ocpp::v2::MutabilityEnum::WriteOnly;
    libocpp_listener({}, {"SecurityCtrlr"}, {"BasicAuthPassword"}, {}, attribute, "old-secret", "new-secret");

    ASSERT_TRUE(reported_value.has_value());
    EXPECT_EQ(reported_value.value(), "");
}

TEST_F(ChargePointV2Test, meterValueWithoutEnforcedLimitsHasNoOfferedMeasurands) {
    ocpp::v2::MeterValue reported;
    EXPECT_CALL(*m_libocpp, on_meter_value(EVSE_ID, _)).WillOnce(SaveArg<1>(&reported));

    m_chargepoint.on_meter_value(EVSE_ID, std::nullopt, meter_value_wh(100.0F));

    EXPECT_FALSE(sampled_value_of(reported, ocpp::v2::MeasurandEnum::Current_Offered).has_value());
    EXPECT_FALSE(sampled_value_of(reported, ocpp::v2::MeasurandEnum::Power_Offered).has_value());
}

TEST_F(ChargePointV2Test, meterValueCarriesOfferedLimitsOfItsEvse) {
    ocpp::v2::GetVariableResult supply_voltage;
    supply_voltage.attributeStatus = ocpp::v2::GetVariableStatusEnum::Accepted;
    supply_voltage.attributeValue = "240";
    ON_CALL(*m_libocpp, get_variables(_))
        .WillByDefault(Return(std::vector<ocpp::v2::GetVariableResult>{supply_voltage}));

    types::energy::EnforcedLimits limits;
    limits.limits_root_side.ac_max_current_A = {16.5F, "source"};
    limits.limits_root_side.ac_max_phase_count = {3, "source"};
    m_chargepoint.on_enforced_limits(EVSE_ID, limits);

    ocpp::v2::MeterValue reported;
    ocpp::v2::MeterValue reported_other_evse;
    EXPECT_CALL(*m_libocpp, on_meter_value(EVSE_ID, _)).WillOnce(SaveArg<1>(&reported));
    EXPECT_CALL(*m_libocpp, on_meter_value(EVSE_ID + 1, _)).WillOnce(SaveArg<1>(&reported_other_evse));

    m_chargepoint.on_meter_value(EVSE_ID, std::nullopt, meter_value_wh(100.0F));
    m_chargepoint.on_meter_value(EVSE_ID + 1, std::nullopt, meter_value_wh(100.0F));

    const auto current = sampled_value_of(reported, ocpp::v2::MeasurandEnum::Current_Offered);
    const auto power = sampled_value_of(reported, ocpp::v2::MeasurandEnum::Power_Offered);
    ASSERT_TRUE(current.has_value());
    ASSERT_TRUE(power.has_value());
    EXPECT_FLOAT_EQ(current->value, 16.5F);
    EXPECT_EQ(current->unitOfMeasure.value().unit, "A");
    EXPECT_EQ(current->location, ocpp::v2::LocationEnum::Outlet);
    EXPECT_FLOAT_EQ(power->value, 11880.0F);
    EXPECT_EQ(power->unitOfMeasure.value().unit, "W");

    EXPECT_FALSE(sampled_value_of(reported_other_evse, ocpp::v2::MeasurandEnum::Current_Offered).has_value());
}

TEST_F(ChargePointV2Test, offeredPowerFallsBackToLowVoltage) {
    types::energy::EnforcedLimits limits;
    limits.limits_root_side.ac_max_current_A = {10.0F, "source"};
    limits.limits_root_side.ac_max_phase_count = {1, "source"};
    m_chargepoint.on_enforced_limits(EVSE_ID, limits);

    ocpp::v2::MeterValue reported;
    EXPECT_CALL(*m_libocpp, on_meter_value(EVSE_ID, _)).WillOnce(SaveArg<1>(&reported));
    m_chargepoint.on_meter_value(EVSE_ID, std::nullopt, meter_value_wh(100.0F));

    const auto power = sampled_value_of(reported, ocpp::v2::MeasurandEnum::Power_Offered);
    ASSERT_TRUE(power.has_value());
    EXPECT_FLOAT_EQ(power->value, 2300.0F);
}

GenericChargePointInterface::EventInfo inoperative_event(const std::vector<std::string>& caused_by,
                                                         bool cleared = false) {
    GenericChargePointInterface::EventInfo event{};
    event.event_id = 2;
    event.evse_id = EVSE_ID;
    event.event_cleared = cleared;
    Everest::error::Error error;
    error.type = "evse_manager/Inoperative";
    for (const auto& cause : caused_by) {
        error.caused_by.emplace_back(cause);
    }
    event.error = error;
    return event;
}

TEST_F(ChargePointV2Test, inoperativeIsReportedAsAnEventByDefault) {
    EXPECT_CALL(*m_libocpp, on_event(testing::SizeIs(1))).Times(2);

    m_chargepoint.on_event(inoperative_event({"cause"}));
    m_chargepoint.on_event(inoperative_event({"cause"}, true));
}

TEST_F(ChargePointV2Test, inoperativeIsNotReportedAsAnEventWhenItsCausesAreReportedInItsPlace) {
    ON_CALL(m_callbacks, report_causes_of_inoperative()).WillByDefault(Return(true));
    EXPECT_CALL(*m_libocpp, on_event(_)).Times(0);

    m_chargepoint.on_event(inoperative_event({"cause"}));
    m_chargepoint.on_event(inoperative_event({"cause"}, true));
}

TEST_F(ChargePointV2Test, inoperativeWithoutCausesIsReportedAsAnEventEvenWhenItsCausesAreReportedInItsPlace) {
    ON_CALL(m_callbacks, report_causes_of_inoperative()).WillByDefault(Return(true));
    EXPECT_CALL(*m_libocpp, on_event(testing::SizeIs(1))).Times(2);

    m_chargepoint.on_event(inoperative_event({}));
    m_chargepoint.on_event(inoperative_event({}, true));
}

TEST_F(ChargePointV2Test, otherErrorsAreReportedAsEventsWhenTheCausesOfInoperativeAreReportedInItsPlace) {
    ON_CALL(m_callbacks, report_causes_of_inoperative()).WillByDefault(Return(true));
    EXPECT_CALL(*m_libocpp, on_event(testing::SizeIs(1)));

    auto event = inoperative_event({});
    event.error->type = "evse_board_support/MREC2GroundFailure";
    m_chargepoint.on_event(event);
}

// key-only (empty component) get request is passed through unchanged; rejection comes from libocpp
TEST_F(ChargePointV2Test, getVariablesEmptyComponentIsPassedThrough) {
    ocpp::v2::GetVariableData data;
    data.variable.name = "HeartbeatInterval";

    ocpp::v2::GetVariableResult rejected;
    rejected.attributeStatus = ocpp::v2::GetVariableStatusEnum::UnknownComponent;
    rejected.component = data.component;
    rejected.variable = data.variable;

    EXPECT_CALL(*m_libocpp, get_variables(Truly([](const std::vector<ocpp::v2::GetVariableData>& requests) {
        return requests.size() == 1 && requests[0].component.name.get().empty() &&
               requests[0].variable.name.get() == "HeartbeatInterval";
    }))).WillOnce(Return(std::vector<ocpp::v2::GetVariableResult>{rejected}));

    const auto results = m_chargepoint.get_variables({data});

    ASSERT_EQ(results.size(), 1);
    EXPECT_EQ(results[0].attributeStatus, ocpp::v2::GetVariableStatusEnum::UnknownComponent);
    EXPECT_EQ(results[0].component.name.get(), "");
    EXPECT_EQ(results[0].variable.name.get(), "HeartbeatInterval");
}

// key-only (empty component) set request is passed through unchanged; rejection comes from libocpp
TEST_F(ChargePointV2Test, setVariablesEmptyComponentIsPassedThrough) {
    ocpp::v2::SetVariableData data;
    data.attributeValue = "42";
    data.variable.name = "HeartbeatInterval";

    ocpp::v2::SetVariableResult rejected;
    rejected.attributeStatus = ocpp::v2::SetVariableStatusEnum::Rejected;
    rejected.component = data.component;
    rejected.variable = data.variable;

    std::map<ocpp::v2::SetVariableData, ocpp::v2::SetVariableResult> libocpp_result;
    libocpp_result.emplace(data, rejected);
    EXPECT_CALL(*m_libocpp, set_variables(Truly([](const std::vector<ocpp::v2::SetVariableData>& requests) {
                                              return requests.size() == 1 && requests[0].component.name.get().empty() &&
                                                     requests[0].variable.name.get() == "HeartbeatInterval";
                                          }),
                                          "test"))
        .WillOnce(Return(libocpp_result));

    const auto results = m_chargepoint.set_variables({data}, "test");

    ASSERT_EQ(results.size(), 1);
    EXPECT_EQ(results[0].result.attributeStatus, ocpp::v2::SetVariableStatusEnum::Rejected);
    EXPECT_EQ(results[0].result.component.name.get(), "");
    EXPECT_EQ(results[0].result.variable.name.get(), "HeartbeatInterval");
    EXPECT_FALSE(results[0].monitor_value.has_value()); // libocpp owns monitors on the v2 path
}

} // namespace
