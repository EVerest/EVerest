// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <atomic>
#include <chrono>
#include <future>
#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <iostream>
#include <memory>
#include <thread>

#include <everest/helpers/helpers.hpp>
#include <everest/logging.hpp>
#include <utils/date.hpp>

#include <AuthHandler.hpp>
#include <FakeAuthReceiver.hpp>
#include <generated/interfaces/kvs/Interface.hpp>

using ::testing::_;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::Field;
using ::testing::Invoke;
using ::testing::MockFunction;
using ::testing::Optional;
using ::testing::Return;
using ::testing::StrictMock;

namespace module {

const static std::string VALID_TOKEN_1 = "VALID_RFID_1"; // SAME PARENT_ID
const static std::string VALID_TOKEN_2 = "VALID_RFID_2";
const static std::string VALID_TOKEN_3 = "VALID_RFID_3"; // SAME PARENT_ID
const static std::string INVALID_TOKEN = "INVALID_RFID";
const static std::string PARENT_ID_TOKEN = "PARENT_RFID";
const static int32_t CONNECTION_TIMEOUT = 1;

static SessionEvent get_session_started_event(const types::evse_manager::StartSessionReason& reason) {
    SessionEvent session_event;
    session_event.event = SessionEventEnum::SessionStarted;
    SessionStarted session_started;
    session_started.reason = reason;
    session_event.session_started = session_started;
    return session_event;
}

static SessionEvent get_session_event(const SessionEventEnum event) {
    SessionEvent session_event;
    session_event.event = event;
    return session_event;
}

static SessionEvent get_transaction_started_event(const ProvidedIdToken provided_token) {
    SessionEvent session_event;
    session_event.event = SessionEventEnum::TransactionStarted;
    TransactionStarted transaction_event;
    transaction_event.meter_value.energy_Wh_import.total = 0;
    transaction_event.id_tag = provided_token;
    session_event.timestamp = Everest::Date::to_rfc3339(date::utc_clock::now());
    session_event.transaction_started = transaction_event;
    return session_event;
}

static ProvidedIdToken get_provided_token(const std::string& id_token,
                                          std::optional<std::vector<int32_t>> connectors = std::nullopt,
                                          std::optional<bool> prevalidated = std::nullopt) {
    ProvidedIdToken provided_token;
    provided_token.id_token = {id_token, types::authorization::IdTokenType::ISO14443};
    provided_token.authorization_type = types::authorization::AuthorizationType::RFID;
    if (connectors) {
        provided_token.connectors.emplace(connectors.value());
    }
    if (prevalidated) {
        provided_token.prevalidated.emplace(prevalidated.value());
    }
    return provided_token;
}

class AuthTest : public ::testing::Test {

protected:
    std::unique_ptr<AuthHandler> auth_handler;
    std::unique_ptr<FakeAuthReceiver> auth_receiver;
    testing::MockFunction<bool(json message)> send_callback_mock;
    StrictMock<MockFunction<void(const ProvidedIdToken& token, TokenValidationStatus status)>>
        mock_publish_token_validation_status_callback;
    testing::MockFunction<void(const int evse_index, const StopTransactionRequest& request)>
        mock_stop_transaction_callback;
    testing::MockFunction<void(const int evse_index)> mock_withdraw_authorization_callback_mock;

    void SetUp() override {
        std::vector<int32_t> evse_indices{0, 1};
        this->auth_receiver = std::make_unique<FakeAuthReceiver>(evse_indices);

        this->init_auth_handler(SelectionAlgorithm::PlugEvents);
    }

    // Builds the auth handler with the given \p selection_algorithm, registers all test callbacks and inits the
    // evses. SetUp uses PlugEvents; tests that need a different selection algorithm call this again to rebuild.
    void init_auth_handler(SelectionAlgorithm selection_algorithm) {
        const std::string id = "auth_handler_test_id";
        this->auth_handler = std::make_unique<AuthHandler>(selection_algorithm, CONNECTION_TIMEOUT, true, false, false,
                                                           true, false, id, nullptr);

        this->auth_handler->register_notify_evse_callback([this](const int evse_index,
                                                                 const ProvidedIdToken& provided_token,
                                                                 const ValidationResult& validation_result) {
            EVLOG_debug << "Authorize called with evse_index#" << evse_index << " and id_token "
                        << provided_token.id_token.value;
            if (validation_result.authorization_status == AuthorizationStatus::Accepted) {
                this->auth_receiver->authorize(evse_index);
            } else {
                this->auth_receiver->deauthorize(evse_index);
            }
        });
        this->auth_handler->register_withdraw_authorization_callback([this](int32_t evse_index) {
            EVLOG_debug << "DeAuthorize called with evse_index#" << evse_index;
            this->auth_receiver->deauthorize(evse_index);
            this->mock_withdraw_authorization_callback_mock.Call(evse_index);
        });
        this->auth_handler->register_stop_transaction_callback(
            [this](int32_t evse_index, const StopTransactionRequest& request) {
                EVLOG_debug << "Stop transaction called with evse_index#" << evse_index << " and reason "
                            << stop_transaction_reason_to_string(request.reason);
                this->auth_receiver->deauthorize(evse_index);
                this->mock_stop_transaction_callback.Call(evse_index, request);
            });

        this->auth_handler->register_validate_token_callback([](const ProvidedIdToken& provided_token) {
            std::vector<ValidationResult> validation_results;
            const auto id_token = provided_token.id_token.value;

            ValidationResult result_1;
            result_1.authorization_status = AuthorizationStatus::Invalid;

            ValidationResult result_2;
            if (everest::helpers::is_equal_case_insensitive(id_token, VALID_TOKEN_1) ||
                everest::helpers::is_equal_case_insensitive(id_token, VALID_TOKEN_3)) {
                result_2.authorization_status = AuthorizationStatus::Accepted;
                result_2.parent_id_token = {PARENT_ID_TOKEN, types::authorization::IdTokenType::ISO14443};
            } else if (everest::helpers::is_equal_case_insensitive(id_token, VALID_TOKEN_2)) {
                result_2.authorization_status = AuthorizationStatus::Accepted;
            } else {
                result_2.authorization_status = AuthorizationStatus::Invalid;
            }

            validation_results.push_back(result_1);
            validation_results.push_back(result_2);

            return validation_results;
        });

        this->auth_handler->register_reservation_cancelled_callback(
            [](const std::optional<int32_t> evse_index, const int32_t reservation_id, const ReservationEndReason reason,
               const bool send_reservation_update) {
                EVLOG_info << "Signaling reservating cancelled to evse#"
                           << (evse_index.has_value() ? evse_index.value() : 0);
            });

        this->auth_handler->register_publish_token_validation_status_callback(
            [this](const ProvidedIdToken& token, TokenValidationStatus status,
                   const std::vector<MessageContent>& /*tariff_messages*/) {
                mock_publish_token_validation_status_callback.Call(token, status);
            });

        this->auth_handler->init_evse(1, 0, {Connector(1, types::evse_manager::ConnectorTypeEnum::cCCS2)});
        this->auth_handler->init_evse(2, 1,
                                      {Connector(1, types::evse_manager::ConnectorTypeEnum::sType2),
                                       Connector(2, types::evse_manager::ConnectorTypeEnum::cCCS2)});
    }

    void TearDown() override {
        SessionEvent event;
        event.event = SessionEventEnum::SessionFinished;
        this->auth_handler->handle_session_event(1, event);
        this->auth_handler->handle_session_event(2, event);
    }

    void expect_used_to_start(const ProvidedIdToken& provided_token) {
        EXPECT_CALL(
            mock_publish_token_validation_status_callback,
            Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
        EXPECT_CALL(mock_publish_token_validation_status_callback,
                    Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
        EXPECT_CALL(
            mock_publish_token_validation_status_callback,
            Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart));
    }
};

/// \brief Test if a connector receives authorization
TEST_F(AuthTest, test_simple_authorization) {
    const SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(1, session_event);

    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken expected = provided_token;
    expected.parent_id_token = {PARENT_ID_TOKEN, types::authorization::IdTokenType::ISO14443};

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback, Call(expected, TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback, Call(expected, TokenValidationStatus::UsedToStart));

    const auto result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test if connector that triggered a SessionStarted event receives authorization when two connectors are
/// referenced in the provided token
TEST_F(AuthTest, test_two_referenced_connectors) {

    const SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(2, session_event);

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart));
    const auto result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(1));
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
}

/// \brief Test if connector that triggered a SessionStarted event receives authorization when two connectors are
/// referenced in the provided token
TEST_F(AuthTest, test_multiple_referenced_connectors) {

    this->auth_handler->init_evse(3, 2, {Connector(1, types::evse_manager::ConnectorTypeEnum::sType2)});
    this->auth_receiver->add_evse_index(2);

    std::vector<int32_t> connectors1{1, 2};
    ProvidedIdToken provided_token1 = get_provided_token(VALID_TOKEN_1, connectors1);

    std::vector<int32_t> connectors2 = {3};
    ProvidedIdToken provided_token2 = get_provided_token(VALID_TOKEN_2, connectors2);

    std::mutex mtx;
    std::condition_variable cv;
    bool processing_called = false;

    // Set up expectations for mock_publish_token_validation_status_callback
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token1.id_token), TokenValidationStatus::Processing))
        .WillOnce(Invoke([&]() {
            std::unique_lock<std::mutex> lock(mtx);
            processing_called = true;
            cv.notify_all();
        }));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token1.id_token), TokenValidationStatus::Accepted));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token1.id_token), TokenValidationStatus::TimedOut));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token2.id_token), TokenValidationStatus::Processing));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token2.id_token), TokenValidationStatus::Accepted));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token2.id_token), TokenValidationStatus::UsedToStart));

    TokenHandlingResult result1;
    std::thread t1([this, &result1, provided_token1] { result1 = this->auth_handler->on_token(provided_token1); });

    // Wait for TokenValidationStatus::Processing to be triggered for t1 before starting t2
    {
        std::unique_lock<std::mutex> lock(mtx);
        cv.wait(lock, [&]() { return processing_called; });
    }

    TokenHandlingResult result2;
    std::thread t2([this, &result2, provided_token2] { result2 = this->auth_handler->on_token(provided_token2); });

    const SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(3, session_event);

    t2.join();

    ASSERT_TRUE(result2 == TokenHandlingResult::USED_TO_START_TRANSACTION);

    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_TRUE(this->auth_receiver->get_authorization(2));

    SessionEvent session_event2 = get_transaction_started_event(provided_token2);
    this->auth_handler->handle_session_event(3, session_event2);

    t1.join();
    ASSERT_TRUE(result1 == TokenHandlingResult::TIMEOUT);
}

/// \brief Test three authorization requests for different referenced EVSEs with only one EV plugin. Two requests should
/// timeout, one should receive authorization
TEST_F(AuthTest, test_multiple_authorization_requests) {
    std::vector<int32_t> connectors1{1, 2};
    std::vector<int32_t> connectors2{3, 4};
    std::vector<int32_t> connectors3{5, 6};

    this->auth_handler->init_evse(3, 2, {Connector(1, types::evse_manager::ConnectorTypeEnum::sType2)});
    this->auth_handler->init_evse(4, 3, {Connector(1, types::evse_manager::ConnectorTypeEnum::sType2)});
    this->auth_handler->init_evse(5, 4, {Connector(1, types::evse_manager::ConnectorTypeEnum::sType2)});
    this->auth_handler->init_evse(6, 5, {Connector(1, types::evse_manager::ConnectorTypeEnum::sType2)});
    this->auth_receiver->add_evse_index(2);
    this->auth_receiver->add_evse_index(3);
    this->auth_receiver->add_evse_index(4);
    this->auth_receiver->add_evse_index(5);

    ProvidedIdToken provided_token1 = get_provided_token(VALID_TOKEN_1, connectors1);
    ProvidedIdToken provided_token2 = get_provided_token(VALID_TOKEN_2, connectors2);
    ProvidedIdToken provided_token3 = get_provided_token(VALID_TOKEN_3, connectors3);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token1.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token1.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token1.id_token), TokenValidationStatus::TimedOut));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token2.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token2.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token2.id_token), TokenValidationStatus::TimedOut));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token3.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token3.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token3.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token3.id_token), TokenValidationStatus::TimedOut))
        .Times(0);

    TokenHandlingResult result1;
    TokenHandlingResult result2;
    TokenHandlingResult result3;

    std::thread t1([this, provided_token1, &result1]() { result1 = this->auth_handler->on_token(provided_token1); });
    std::thread t2([this, provided_token2, &result2]() { result2 = this->auth_handler->on_token(provided_token2); });
    std::thread t3([this, provided_token3, &result3]() { result3 = this->auth_handler->on_token(provided_token3); });

    SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(6, session_event);

    t3.join();

    SessionEvent transaction_started_event = get_transaction_started_event(provided_token3);
    this->auth_handler->handle_session_event(6, transaction_started_event);

    ASSERT_TRUE(this->auth_receiver->get_authorization(5));
    ASSERT_TRUE(result3 == TokenHandlingResult::USED_TO_START_TRANSACTION);

    t1.join();
    t2.join();

    ASSERT_TRUE(result1 == TokenHandlingResult::TIMEOUT);
    ASSERT_TRUE(result2 == TokenHandlingResult::TIMEOUT);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
    ASSERT_FALSE(this->auth_receiver->get_authorization(2));
    ASSERT_FALSE(this->auth_receiver->get_authorization(3));
    ASSERT_FALSE(this->auth_receiver->get_authorization(4));
}

/// \brief Test if a transaction is stopped when an id_token is swiped twice
TEST_F(AuthTest, test_stop_transaction) {
    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);

    SessionEvent session_event1 = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    SessionEvent session_event2 = get_transaction_started_event(provided_token);

    this->auth_handler->handle_session_event(1, session_event1);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing))
        .Times(2);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted))
        .Times(1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart))
        .Times(1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStop))
        .Times(1);
    auto result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));

    this->auth_handler->handle_session_event(1, session_event2);

    // second swipe to finish transaction
    result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_STOP_TRANSACTION);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test that a BankCard token that started a transaction stops it when presented again, without invoking the
/// validators a second time (a second validation would reserve money from the card again)
TEST_F(AuthTest, test_stop_transaction_with_bank_card) {
    int validate_calls = 0;
    this->auth_handler->register_validate_token_callback([&validate_calls](const ProvidedIdToken&) {
        validate_calls++;
        ValidationResult result;
        result.authorization_status = AuthorizationStatus::Accepted;
        return std::vector<ValidationResult>{result};
    });

    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);
    provided_token.authorization_type = types::authorization::AuthorizationType::BankCard;

    SessionEvent session_event1 = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    SessionEvent session_event2 = get_transaction_started_event(provided_token);

    this->auth_handler->handle_session_event(1, session_event1);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing))
        .Times(2);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted))
        .Times(1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart))
        .Times(1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStop))
        .Times(1);
    EXPECT_CALL(mock_stop_transaction_callback, Call(0, _)).Times(1);

    auto result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_EQ(validate_calls, 1);

    this->auth_handler->handle_session_event(1, session_event2);

    // second presentation of the same bank card stops the transaction without another validation
    result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_STOP_TRANSACTION);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_EQ(validate_calls, 1);
}

/// \brief Test that a transaction is not stopped when an id_token is swiped twice and stop_transaction_on_reswipe is
/// false. Instead, UsedToReauthorize shall be published on every reswipe
TEST_F(AuthTest, test_reswipe_publishes_used_to_reauthorize) {
    this->auth_handler->set_stop_transaction_on_reswipe(false);

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);

    SessionEvent session_event1 = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    SessionEvent session_event2 = get_transaction_started_event(provided_token);

    this->auth_handler->handle_session_event(1, session_event1);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing))
        .Times(3);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted))
        .Times(1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart))
        .Times(1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(testing::AllOf(Field(&ProvidedIdToken::id_token, provided_token.id_token),
                                    Field(&ProvidedIdToken::connectors, testing::Optional(std::vector<int32_t>{1}))),
                     TokenValidationStatus::UsedToReauthorize))
        .Times(2);
    EXPECT_CALL(mock_stop_transaction_callback, Call(_, _)).Times(0);

    auto result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));

    this->auth_handler->handle_session_event(1, session_event2);

    // second swipe does not stop the transaction
    result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_REAUTHORIZE);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));

    // a third swipe publishes UsedToReauthorize again
    result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_REAUTHORIZE);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test that a transaction is not stopped by a token with matching parent_id_token when
/// stop_transaction_on_reswipe is false. Instead, UsedToReauthorize shall be published
TEST_F(AuthTest, test_parent_id_reswipe_publishes_used_to_reauthorize) {
    this->auth_handler->set_stop_transaction_on_reswipe(false);

    TokenHandlingResult result;

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken provided_token_2 = get_provided_token(VALID_TOKEN_3, connectors);

    SessionEvent session_event1 = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);

    this->auth_handler->handle_session_event(1, session_event1);

    SessionEvent session_event2 = get_transaction_started_event(provided_token_1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Processing));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(testing::AllOf(Field(&ProvidedIdToken::id_token, provided_token_2.id_token),
                                    Field(&ProvidedIdToken::connectors, testing::Optional(std::vector<int32_t>{1}))),
                     TokenValidationStatus::UsedToReauthorize));
    EXPECT_CALL(mock_stop_transaction_callback, Call(_, _)).Times(0);

    // swipe VALID_TOKEN_1
    std::thread t2([this, provided_token_1, &result]() { result = this->auth_handler->on_token(provided_token_1); });
    std::thread t3([this, session_event2]() { this->auth_handler->handle_session_event(1, session_event2); });

    t2.join();
    t3.join();

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));

    // swipe VALID_TOKEN_3 with the same parent_id_token; transaction shall not be stopped
    std::thread t4([this, provided_token_2, &result]() { result = this->auth_handler->on_token(provided_token_2); });

    t4.join();

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_REAUTHORIZE);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test that a token of a type other than RFID or BankCard does not stop the transaction of a token
/// sharing its parent id, even if stop_transaction_on_reswipe is true
TEST_F(AuthTest, test_stop_transaction_on_reswipe_ignores_non_rfid_token_with_same_parent_id) {
    this->auth_handler->set_stop_transaction_on_reswipe(true);

    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken provided_token_2 = get_provided_token(VALID_TOKEN_3, connectors);
    provided_token_2.authorization_type = types::authorization::AuthorizationType::OCPP;

    SessionEvent session_event1 = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    SessionEvent session_event2 = get_transaction_started_event(provided_token_1);

    this->auth_handler->handle_session_event(1, session_event1);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Rejected));
    EXPECT_CALL(mock_stop_transaction_callback, Call(_, _)).Times(0);

    auto result = this->auth_handler->on_token(provided_token_1);
    ASSERT_EQ(result, TokenHandlingResult::USED_TO_START_TRANSACTION);

    this->auth_handler->handle_session_event(1, session_event2);

    result = this->auth_handler->on_token(provided_token_2);
    ASSERT_EQ(result, TokenHandlingResult::NO_CONNECTOR_AVAILABLE);
}

/// \brief Simple test to test if authorize first and plugin provides authorization
TEST_F(AuthTest, test_authorize_first) {

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart));
    TokenHandlingResult result;

    std::thread t1([this, provided_token, &result]() { result = this->auth_handler->on_token(provided_token); });

    SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);

    std::thread t2([this, session_event]() { this->auth_handler->handle_session_event(1, session_event); });

    t1.join();
    t2.join();

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test if swiping the same card several times and timeout is handled correctly
TEST_F(AuthTest, test_swipe_multiple_times_with_timeout) {
    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing))
        .Times(2);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted))
        .Times(2);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::TimedOut))
        .Times(1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart))
        .Times(1);
    TokenHandlingResult result1;
    TokenHandlingResult result2;
    TokenHandlingResult result3;
    TokenHandlingResult result4;
    TokenHandlingResult result5;

    std::thread t1([this, provided_token, &result1]() { result1 = this->auth_handler->on_token(provided_token); });
    std::thread t2([this, provided_token, &result2]() { result2 = this->auth_handler->on_token(provided_token); });
    std::thread t3([this, provided_token, &result3]() { result3 = this->auth_handler->on_token(provided_token); });
    std::thread t4([this, provided_token, &result4]() { result4 = this->auth_handler->on_token(provided_token); });

    // wait for timeout
    std::this_thread::sleep_for(std::chrono::seconds(CONNECTION_TIMEOUT + 1));

    t1.join();
    t2.join();
    t3.join();
    t4.join();

    std::vector<TokenHandlingResult> results = {result1, result2, result3, result4};

    // Count occurrences of TIMEOUT and ALREADY_IN_PROCESS
    int timeout_count = std::count(results.begin(), results.end(), TokenHandlingResult::TIMEOUT);
    int in_process_count = std::count(results.begin(), results.end(), TokenHandlingResult::ALREADY_IN_PROCESS);

    // Assert that exactly one result is TIMEOUT and the others are ALREADY_IN_PROCESS
    ASSERT_EQ(timeout_count, 1);
    ASSERT_EQ(in_process_count, 3);

    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));

    std::thread t5([this, provided_token, &result5]() { result5 = this->auth_handler->on_token(provided_token); });

    SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    std::thread t6([this, session_event]() { this->auth_handler->handle_session_event(2, session_event); });

    t5.join();
    t6.join();

    ASSERT_TRUE(result5 == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_TRUE(this->auth_receiver->get_authorization(1));
}

/// \brief Test if swiping two different cars will be processed and used for two seperate transactions
TEST_F(AuthTest, test_two_id_tokens) {
    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken provided_token_2 = get_provided_token(VALID_TOKEN_2, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::UsedToStart));
    TokenHandlingResult result1;
    TokenHandlingResult result2;

    std::thread t1([this, provided_token_1, &result1]() { result1 = this->auth_handler->on_token(provided_token_1); });
    std::thread t2([this, provided_token_2, &result2]() { result2 = this->auth_handler->on_token(provided_token_2); });

    SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    std::thread t3([this, session_event]() { this->auth_handler->handle_session_event(1, session_event); });
    std::thread t4([this, session_event]() { this->auth_handler->handle_session_event(2, session_event); });

    t1.join();
    t2.join();
    t3.join();
    t4.join();

    ASSERT_TRUE(result1 == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(result2 == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_TRUE(this->auth_receiver->get_authorization(1));
}

/// \brief Test if two transactions can be started for two succeeding plugins before two card swipes
TEST_F(AuthTest, test_two_plugins) {

    TokenHandlingResult result1;
    TokenHandlingResult result2;

    SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);

    std::thread t1([this, session_event]() { this->auth_handler->handle_session_event(1, session_event); });
    std::thread t2([this, session_event]() { this->auth_handler->handle_session_event(2, session_event); });

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken provided_token_2 = get_provided_token(VALID_TOKEN_2, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Processing));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Accepted));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::UsedToStart));

    std::thread t3([this, provided_token_1, &result1]() { result1 = this->auth_handler->on_token(provided_token_1); });
    std::thread t4([this, provided_token_2, &result2]() { result2 = this->auth_handler->on_token(provided_token_2); });

    t1.join();
    t2.join();
    t3.join();
    t4.join();

    ASSERT_TRUE(result1 == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(result2 == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_TRUE(this->auth_receiver->get_authorization(1));
}

/// \brief Test if a connector receives authorization after subsequent plug-in and plug-out events
TEST_F(AuthTest, test_authorization_after_plug_in_and_plug_out) {
    TokenHandlingResult result1;
    TokenHandlingResult result2;
    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connectors);

    // Plug-in and plug-out event on connector 1
    SessionEvent session_event_connected =
        get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    SessionEvent session_event_disconnected;
    session_event_disconnected.event = SessionEventEnum::SessionFinished;
    this->auth_handler->handle_session_event(1, session_event_connected);
    this->auth_handler->handle_session_event(1, session_event_disconnected);

    // Swipe RFID
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::UsedToStart));
    std::thread t3([this, provided_token_1, &result1]() { result1 = this->auth_handler->on_token(provided_token_1); });

    // Plug-in on connector 2, conntector 2 should be authorized
    std::thread t4(
        [this, session_event_connected]() { this->auth_handler->handle_session_event(2, session_event_connected); });

    t3.join();
    t4.join();

    ASSERT_TRUE(result1 == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_TRUE(this->auth_receiver->get_authorization(1));
}

/// \brief Test if transactions can be started for two succeeding plugins before one valid and one invalid card swipe
TEST_F(AuthTest, test_two_plugins_with_invalid_rfid) {

    TokenHandlingResult result1;
    TokenHandlingResult result2;

    SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);

    // PlugEvents authorizes the earliest plug in, so racing the two events leaves it undefined which
    // evse the valid token starts. Plug in sequentially so the order is deterministic.
    this->auth_handler->handle_session_event(1, session_event);
    this->auth_handler->handle_session_event(2, session_event);

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken provided_token_2 = get_provided_token(INVALID_TOKEN, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Processing));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Rejected));
    std::thread t3([this, provided_token_1, &result1]() { result1 = this->auth_handler->on_token(provided_token_1); });
    t3.join();

    ASSERT_TRUE(result1 == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));

    std::thread t4([this, provided_token_2, &result2]() { result2 = this->auth_handler->on_token(provided_token_2); });
    t4.join();

    ASSERT_TRUE(result2 == TokenHandlingResult::REJECTED);
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief With the PlugEvents algorithm, when two EVSEs plug in at different times and a single token references
/// both, the EVSE that plugged in *first* (the earliest pending plug in) receives the authorization.
TEST_F(AuthTest, test_plug_events_selects_first_plugin) {

    SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);

    // evse#2 plugs in first, evse#1 afterwards. With PlugEvents the earliest plug in (evse#2) must be selected.
    // Plug in sequentially so the order is deterministic.
    this->auth_handler->handle_session_event(2, session_event);
    this->auth_handler->handle_session_event(1, session_event);

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart));

    const auto result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    // evse#2 (evse_index 1) plugged in first and must receive the authorization, not evse#1 (evse_index 0)
    ASSERT_TRUE(this->auth_receiver->get_authorization(1));
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
}

/// \brief With the PlugEventsLIFO algorithm, when two EVSEs plug in at different times and a single token references
/// both, the EVSE that plugged in *most recently* receives the authorization.
TEST_F(AuthTest, test_plug_events_lifo_selects_most_recent_plugin) {

    this->init_auth_handler(SelectionAlgorithm::PlugEventsLIFO);

    SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);

    // evse#2 plugs in first, evse#1 afterwards. With PlugEventsLIFO the most recent plug in (evse#1) must be selected.
    // Plug in sequentially so the order is deterministic.
    this->auth_handler->handle_session_event(2, session_event);
    this->auth_handler->handle_session_event(1, session_event);

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart));

    const auto result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    // evse#1 (evse_index 0) plugged in most recently and must receive the authorization, not evse#2 (evse_index 1)
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

TEST(AuthConversionsTest, string_to_selection_triggers) {
    using conversions::string_to_selection_triggers;
    EXPECT_EQ(string_to_selection_triggers("EVConnected"), std::set<SelectionTrigger>{SelectionTrigger::EVConnected});
    EXPECT_EQ(string_to_selection_triggers(" EVConnected , EVSECableInserted "),
              (std::set<SelectionTrigger>{SelectionTrigger::EVConnected, SelectionTrigger::EVSECableInserted}));
    EXPECT_EQ(string_to_selection_triggers("Unknown,EVSECableInserted,"),
              std::set<SelectionTrigger>{SelectionTrigger::EVSECableInserted});
    EXPECT_EQ(string_to_selection_triggers(""), std::set<SelectionTrigger>{SelectionTrigger::EVConnected});
    EXPECT_EQ(string_to_selection_triggers("Unknown"), std::set<SelectionTrigger>{SelectionTrigger::EVConnected});
}

/// \brief By default only EVConnected counts as a plug in: an earlier EVSECableInserted on evse#2 is not a candidate
TEST_F(AuthTest, test_cable_inserted_is_no_plug_in_by_default) {
    this->auth_handler->handle_session_event(2, get_session_event(SessionEventEnum::EVSECableInserted));
    this->auth_handler->handle_session_event(
        1, get_session_started_event(types::evse_manager::StartSessionReason::EVConnected));

    const auto provided_token = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});
    expect_used_to_start(provided_token);

    ASSERT_EQ(this->auth_handler->on_token(provided_token), TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief With EVSECableInserted as trigger, the cable inserted at evse#2 is the earliest plug in and is selected
TEST_F(AuthTest, test_cable_inserted_counts_as_plug_in_when_configured) {
    this->auth_handler->set_selection_triggers({SelectionTrigger::EVConnected, SelectionTrigger::EVSECableInserted});

    this->auth_handler->handle_session_event(2, get_session_event(SessionEventEnum::EVSECableInserted));
    this->auth_handler->handle_session_event(
        1, get_session_started_event(types::evse_manager::StartSessionReason::EVConnected));

    const auto provided_token = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});
    expect_used_to_start(provided_token);

    ASSERT_EQ(this->auth_handler->on_token(provided_token), TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_TRUE(this->auth_receiver->get_authorization(1));
}

/// \brief With only EVSECableInserted as trigger, EVConnected is no plug in
TEST_F(AuthTest, test_ev_connected_is_no_plug_in_with_cable_inserted_only) {
    this->auth_handler->set_selection_triggers({SelectionTrigger::EVSECableInserted});

    this->auth_handler->handle_session_event(
        1, get_session_started_event(types::evse_manager::StartSessionReason::EVConnected));
    this->auth_handler->handle_session_event(2, get_session_event(SessionEventEnum::EVSECableInserted));

    const auto provided_token = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});
    expect_used_to_start(provided_token);

    ASSERT_EQ(this->auth_handler->on_token(provided_token), TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_TRUE(this->auth_receiver->get_authorization(1));
}

/// \brief The EVConnected following an EVSECableInserted of the same EVSE is not registered as a second, more recent
/// plug in
TEST_F(AuthTest, test_ev_connected_after_cable_inserted_is_same_plug_in) {
    this->init_auth_handler(SelectionAlgorithm::PlugEventsLIFO);
    this->auth_handler->set_selection_triggers({SelectionTrigger::EVConnected, SelectionTrigger::EVSECableInserted});

    const auto ev_connected = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(2, get_session_event(SessionEventEnum::EVSECableInserted));
    this->auth_handler->handle_session_event(1, ev_connected);
    this->auth_handler->handle_session_event(2, ev_connected);

    const auto provided_token = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});
    expect_used_to_start(provided_token);

    ASSERT_EQ(this->auth_handler->on_token(provided_token), TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief A EVSECableInserted following the EVConnected of the same EVSE is not registered as a second plug in
TEST_F(AuthTest, test_cable_inserted_after_ev_connected_is_same_plug_in) {
    this->init_auth_handler(SelectionAlgorithm::PlugEventsLIFO);
    this->auth_handler->set_selection_triggers({SelectionTrigger::EVConnected, SelectionTrigger::EVSECableInserted});

    const auto ev_connected = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(2, ev_connected);
    this->auth_handler->handle_session_event(1, ev_connected);
    this->auth_handler->handle_session_event(2, get_session_event(SessionEventEnum::EVSECableInserted));

    const auto provided_token = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});
    expect_used_to_start(provided_token);

    ASSERT_EQ(this->auth_handler->on_token(provided_token), TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Removing the cable ends a plug in registered by EVSECableInserted, even though no session was started
TEST_F(AuthTest, test_cable_removed_ends_cable_plug_in) {
    this->auth_handler->set_selection_triggers({SelectionTrigger::EVConnected, SelectionTrigger::EVSECableInserted});

    this->auth_handler->handle_session_event(2, get_session_event(SessionEventEnum::EVSECableInserted));
    this->auth_handler->handle_session_event(2, get_session_event(SessionEventEnum::EVSECableRemoved));
    this->auth_handler->handle_session_event(
        1, get_session_started_event(types::evse_manager::StartSessionReason::EVConnected));

    const auto provided_token = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});
    expect_used_to_start(provided_token);

    ASSERT_EQ(this->auth_handler->on_token(provided_token), TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief After the plug in timeout of a cable plug in, connecting the EV does not count as a new plug in; the cable
/// has to be replugged
TEST_F(AuthTest, test_cable_plug_in_timeout_requires_cable_replug) {
    this->auth_handler->set_selection_triggers({SelectionTrigger::EVConnected, SelectionTrigger::EVSECableInserted});
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(0));

    const auto ev_connected = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(1, get_session_event(SessionEventEnum::EVSECableInserted));
    std::this_thread::sleep_for(std::chrono::milliseconds(CONNECTION_TIMEOUT * 1000 + 500));
    this->auth_handler->handle_session_event(1, ev_connected);
    this->auth_handler->handle_session_event(2, ev_connected);

    const auto provided_token = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});
    expect_used_to_start(provided_token);

    ASSERT_EQ(this->auth_handler->on_token(provided_token), TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_TRUE(this->auth_receiver->get_authorization(1));
}

/// \brief Connecting the EV to the cable restarts the plug in timeout of the cable plug in
TEST_F(AuthTest, test_ev_connected_restarts_cable_plug_in_timeout) {
    this->auth_handler->set_selection_triggers({SelectionTrigger::EVConnected, SelectionTrigger::EVSECableInserted});
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(_)).Times(0);

    this->auth_handler->handle_session_event(1, get_session_event(SessionEventEnum::EVSECableInserted));
    std::this_thread::sleep_for(std::chrono::milliseconds(CONNECTION_TIMEOUT * 700));
    this->auth_handler->handle_session_event(
        1, get_session_started_event(types::evse_manager::StartSessionReason::EVConnected));
    // Past the timeout counted from the cable insertion, within the one counted from the EV connection
    std::this_thread::sleep_for(std::chrono::milliseconds(CONNECTION_TIMEOUT * 700));

    const auto provided_token = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});
    expect_used_to_start(provided_token);

    ASSERT_EQ(this->auth_handler->on_token(provided_token), TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief A token accepted at a pending cable plug in gets the full connection timeout to connect the EV, counted from
/// the token and not from the cable insertion
TEST_F(AuthTest, test_token_at_cable_plug_in_starts_authorization_timeout) {
    this->auth_handler->set_selection_triggers({SelectionTrigger::EVConnected, SelectionTrigger::EVSECableInserted});
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(0));

    this->auth_handler->handle_session_event(1, get_session_event(SessionEventEnum::EVSECableInserted));
    std::this_thread::sleep_for(std::chrono::milliseconds(CONNECTION_TIMEOUT * 600));

    const auto provided_token = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});
    expect_used_to_start(provided_token);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::TimedOut));

    ASSERT_EQ(this->auth_handler->on_token(provided_token), TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));

    // Past the timeout counted from the cable insertion, within the one counted from the token
    std::this_thread::sleep_for(std::chrono::milliseconds(CONNECTION_TIMEOUT * 600));
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    std::this_thread::sleep_for(std::chrono::milliseconds(CONNECTION_TIMEOUT * 600));
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
}

/// \brief A token accepted after the EV was connected to the cable gets the full connection timeout as well, instead
/// of the remainder of the plug in timeout
TEST_F(AuthTest, test_token_after_ev_connected_to_cable_starts_authorization_timeout) {
    this->auth_handler->set_selection_triggers({SelectionTrigger::EVConnected, SelectionTrigger::EVSECableInserted});
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(0));

    this->auth_handler->handle_session_event(1, get_session_event(SessionEventEnum::EVSECableInserted));
    this->auth_handler->handle_session_event(
        1, get_session_started_event(types::evse_manager::StartSessionReason::EVConnected));
    std::this_thread::sleep_for(std::chrono::milliseconds(CONNECTION_TIMEOUT * 600));

    const auto provided_token = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});
    expect_used_to_start(provided_token);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::TimedOut));

    ASSERT_EQ(this->auth_handler->on_token(provided_token), TokenHandlingResult::USED_TO_START_TRANSACTION);

    // Past the plug in timeout counted from the EV connection, within the timeout counted from the token
    std::this_thread::sleep_for(std::chrono::milliseconds(CONNECTION_TIMEOUT * 600));
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    std::this_thread::sleep_for(std::chrono::milliseconds(CONNECTION_TIMEOUT * 600));
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
}

/// \brief Without plug in timeout, an authorization given at a pending cable plug in still times out if no transaction
/// starts, both before and after the EV is connected
TEST_F(AuthTest, test_authorization_at_cable_plug_in_times_out_without_plug_in_timeout) {
    this->auth_handler->set_plug_in_timeout_enabled(false);
    this->auth_handler->set_selection_triggers({SelectionTrigger::EVConnected, SelectionTrigger::EVSECableInserted});
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(0));
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(1));

    this->auth_handler->handle_session_event(1, get_session_event(SessionEventEnum::EVSECableInserted));
    this->auth_handler->handle_session_event(2, get_session_event(SessionEventEnum::EVSECableInserted));
    this->auth_handler->handle_session_event(
        2, get_session_started_event(types::evse_manager::StartSessionReason::EVConnected));

    const auto token_1 = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1});
    const auto token_2 = get_provided_token(VALID_TOKEN_2, std::vector<int32_t>{2});
    expect_used_to_start(token_1);
    expect_used_to_start(token_2);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, token_1.id_token), TokenValidationStatus::TimedOut));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, token_2.id_token), TokenValidationStatus::TimedOut));

    ASSERT_EQ(this->auth_handler->on_token(token_1), TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_EQ(this->auth_handler->on_token(token_2), TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_TRUE(this->auth_receiver->get_authorization(1));

    std::this_thread::sleep_for(std::chrono::milliseconds(CONNECTION_TIMEOUT * 1000 + 500));
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Removing the cable withdraws an authorization held by the cable plug in and reports the token as Withdrawn
TEST_F(AuthTest, test_cable_removed_withdraws_held_authorization) {
    this->auth_handler->set_selection_triggers({SelectionTrigger::EVConnected, SelectionTrigger::EVSECableInserted});
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(0));

    this->auth_handler->handle_session_event(1, get_session_event(SessionEventEnum::EVSECableInserted));

    const auto provided_token = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});
    expect_used_to_start(provided_token);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(AllOf(Field(&ProvidedIdToken::id_token, provided_token.id_token),
                           Field(&ProvidedIdToken::connectors, Optional(ElementsAre(1)))),
                     TokenValidationStatus::Withdrawn));

    ASSERT_EQ(this->auth_handler->on_token(provided_token), TokenHandlingResult::USED_TO_START_TRANSACTION);
    this->auth_handler->handle_session_event(1, get_session_event(SessionEventEnum::EVSECableRemoved));
}

/// \brief Removing a cable that was inserted after the token withdraws the authorization, with and without plug in
/// timeout
TEST_F(AuthTest, test_cable_removed_withdraws_authorization_given_before_cable) {
    this->auth_handler->set_selection_triggers({SelectionTrigger::EVConnected, SelectionTrigger::EVSECableInserted});

    int evse_id = 1;
    for (const bool plug_in_timeout_enabled : {true, false}) {
        this->auth_handler->set_plug_in_timeout_enabled(plug_in_timeout_enabled);
        const auto provided_token =
            get_provided_token(evse_id == 1 ? VALID_TOKEN_1 : VALID_TOKEN_2, std::vector<int32_t>{evse_id});
        expect_used_to_start(provided_token);
        EXPECT_CALL(mock_publish_token_validation_status_callback,
                    Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Withdrawn));
        EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(evse_id - 1));

        ASSERT_EQ(this->auth_handler->on_token(provided_token), TokenHandlingResult::USED_TO_START_TRANSACTION);
        this->auth_handler->handle_session_event(evse_id, get_session_event(SessionEventEnum::EVSECableInserted));
        this->auth_handler->handle_session_event(evse_id, get_session_event(SessionEventEnum::EVSECableRemoved));
        ASSERT_FALSE(this->auth_receiver->get_authorization(evse_id - 1));
        evse_id++;
    }
}

/// \brief A cable inserted while the token waits for a plug in selects the EVSE; the authorization times out if the EV
/// is not connected
TEST_F(AuthTest, test_cable_inserted_after_waiting_token_starts_authorization_timeout) {
    this->auth_handler->set_selection_triggers({SelectionTrigger::EVConnected, SelectionTrigger::EVSECableInserted});
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(0));

    const auto provided_token = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});
    expect_used_to_start(provided_token);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::TimedOut));

    TokenHandlingResult result;
    std::thread t([this, provided_token, &result]() { result = this->auth_handler->on_token(provided_token); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    this->auth_handler->handle_session_event(1, get_session_event(SessionEventEnum::EVSECableInserted));
    t.join();

    ASSERT_EQ(result, TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));

    std::this_thread::sleep_for(std::chrono::milliseconds(CONNECTION_TIMEOUT * 1000 + 500));
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
}

/// \brief A cable inserted at an authorized EVSE replaces the authorization timeout by the plug in timeout, which
/// reports the token as TimedOut when it withdraws the authorization
TEST_F(AuthTest, test_cable_inserted_replaces_authorization_timeout) {
    this->auth_handler->set_selection_triggers({SelectionTrigger::EVConnected, SelectionTrigger::EVSECableInserted});
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(0));

    const auto provided_token = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1});
    expect_used_to_start(provided_token);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(AllOf(Field(&ProvidedIdToken::id_token, provided_token.id_token),
                           Field(&ProvidedIdToken::connectors, Optional(ElementsAre(1)))),
                     TokenValidationStatus::TimedOut));

    ASSERT_EQ(this->auth_handler->on_token(provided_token), TokenHandlingResult::USED_TO_START_TRANSACTION);
    std::this_thread::sleep_for(std::chrono::milliseconds(CONNECTION_TIMEOUT * 600));
    this->auth_handler->handle_session_event(1, get_session_event(SessionEventEnum::EVSECableInserted));
    // Past the authorization timeout counted from the token, within the plug in timeout counted from the cable
    std::this_thread::sleep_for(std::chrono::milliseconds(CONNECTION_TIMEOUT * 600));
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    std::this_thread::sleep_for(std::chrono::milliseconds(CONNECTION_TIMEOUT * 600));
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
}

/// \brief Without plug in timeout, a cable inserted at an authorized EVSE keeps its authorization timeout running
TEST_F(AuthTest, test_cable_inserted_keeps_authorization_timeout_without_plug_in_timeout) {
    this->auth_handler->set_plug_in_timeout_enabled(false);
    this->auth_handler->set_selection_triggers({SelectionTrigger::EVConnected, SelectionTrigger::EVSECableInserted});
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(0));

    const auto provided_token = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1});
    expect_used_to_start(provided_token);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::TimedOut));

    ASSERT_EQ(this->auth_handler->on_token(provided_token), TokenHandlingResult::USED_TO_START_TRANSACTION);
    std::this_thread::sleep_for(std::chrono::milliseconds(CONNECTION_TIMEOUT * 600));
    this->auth_handler->handle_session_event(1, get_session_event(SessionEventEnum::EVSECableInserted));
    // Past the timeout counted from the token, within one counted from the cable insertion
    std::this_thread::sleep_for(std::chrono::milliseconds(CONNECTION_TIMEOUT * 600));
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
}

/// \brief The SessionFinished that follows a withdrawn authorization registers the plug in of a cable that is still
/// inserted again, so the next token selects the same EVSE
class AuthCablePlugInTest : public AuthTest, public testing::WithParamInterface<SelectionAlgorithm> {
protected:
    void SetUp() override {
        AuthTest::SetUp();
        this->init_auth_handler(GetParam());
        this->auth_handler->set_selection_triggers(
            {SelectionTrigger::EVConnected, SelectionTrigger::EVSECableInserted});
        EXPECT_CALL(mock_publish_token_validation_status_callback, Call(_, _)).Times(testing::AnyNumber());
        EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(_)).Times(testing::AnyNumber());
    }

    void send_event(const int evse_id, const SessionEventEnum event) {
        this->auth_handler->handle_session_event(evse_id, get_session_event(event));
    }

    // The EvseManager answers a withdrawn authorization with these events if no transaction is active
    void finish_session(const int evse_id) {
        this->send_event(evse_id, SessionEventEnum::Deauthorized);
        this->send_event(evse_id, SessionEventEnum::SessionFinished);
    }

    void connect_ev(const int evse_id) {
        this->auth_handler->handle_session_event(
            evse_id, get_session_started_event(types::evse_manager::StartSessionReason::EVConnected));
    }

    TokenHandlingResult present_token(const std::vector<int32_t>& evse_ids = {1, 2}) {
        return this->auth_handler->on_token(get_provided_token(VALID_TOKEN_1, evse_ids));
    }

    void wait_for_timeout() {
        std::this_thread::sleep_for(std::chrono::milliseconds(CONNECTION_TIMEOUT * 1000 + 500));
    }

    void expect_next_token_selects_evse_2() {
        ASSERT_EQ(this->present_token(), TokenHandlingResult::USED_TO_START_TRANSACTION);
        EXPECT_FALSE(this->auth_receiver->get_authorization(0));
        EXPECT_TRUE(this->auth_receiver->get_authorization(1));
    }
};

INSTANTIATE_TEST_SUITE_P(SelectionAlgorithms, AuthCablePlugInTest,
                         testing::Values(SelectionAlgorithm::FindFirst, SelectionAlgorithm::PlugEvents,
                                         SelectionAlgorithm::PlugEventsLIFO));

TEST_P(AuthCablePlugInTest, registered_again_after_authorization_timeout) {
    this->send_event(2, SessionEventEnum::EVSECableInserted);
    ASSERT_EQ(this->present_token(), TokenHandlingResult::USED_TO_START_TRANSACTION);
    this->wait_for_timeout();
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
    this->finish_session(2);

    this->expect_next_token_selects_evse_2();
}

TEST_P(AuthCablePlugInTest, registered_again_after_timeout_of_token_presented_before_cable) {
    ASSERT_EQ(this->present_token({2}), TokenHandlingResult::USED_TO_START_TRANSACTION);
    this->send_event(2, SessionEventEnum::EVSECableInserted);
    this->wait_for_timeout();
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
    this->finish_session(2);

    this->expect_next_token_selects_evse_2();
}

TEST_P(AuthCablePlugInTest, registered_again_after_withdraw_request) {
    this->send_event(2, SessionEventEnum::EVSECableInserted);
    ASSERT_EQ(this->present_token(), TokenHandlingResult::USED_TO_START_TRANSACTION);
    WithdrawAuthorizationRequest request;
    request.evse_id = 2;
    ASSERT_EQ(this->auth_handler->handle_withdraw_authorization(request), WithdrawAuthorizationResult::Accepted);
    this->finish_session(2);

    this->expect_next_token_selects_evse_2();
}

TEST_P(AuthCablePlugInTest, registered_again_after_ev_disconnected_without_token) {
    this->send_event(2, SessionEventEnum::EVSECableInserted);
    this->connect_ev(2);
    this->finish_session(2);

    this->expect_next_token_selects_evse_2();
}

TEST_P(AuthCablePlugInTest, registered_again_restarts_plug_in_timeout) {
    this->send_event(2, SessionEventEnum::EVSECableInserted);
    this->connect_ev(2);
    this->finish_session(2);
    this->wait_for_timeout();

    // EVSE 2 requires a replug
    EXPECT_EQ(this->present_token({2}), TokenHandlingResult::NO_CONNECTOR_AVAILABLE);
    this->send_event(2, SessionEventEnum::EVSECableRemoved);
    this->send_event(2, SessionEventEnum::EVSECableInserted);
    this->expect_next_token_selects_evse_2();
}

TEST_P(AuthCablePlugInTest, not_registered_again_after_transaction) {
    this->send_event(2, SessionEventEnum::EVSECableInserted);
    ASSERT_EQ(this->present_token(), TokenHandlingResult::USED_TO_START_TRANSACTION);
    this->auth_handler->handle_session_event(2, get_transaction_started_event(get_provided_token(VALID_TOKEN_1)));
    this->send_event(2, SessionEventEnum::TransactionFinished);
    this->send_event(2, SessionEventEnum::SessionFinished);
    this->auth_receiver->reset();

    // Only the EV at EVSE 1 is a plug in candidate
    this->connect_ev(1);
    ASSERT_EQ(this->present_token(), TokenHandlingResult::USED_TO_START_TRANSACTION);
    EXPECT_TRUE(this->auth_receiver->get_authorization(0));
    EXPECT_FALSE(this->auth_receiver->get_authorization(1));
}

TEST_P(AuthCablePlugInTest, not_registered_again_after_plug_in_timeout_without_token) {
    this->send_event(2, SessionEventEnum::EVSECableInserted);
    this->connect_ev(2);
    this->wait_for_timeout();
    this->finish_session(2);

    this->connect_ev(1);
    ASSERT_EQ(this->present_token(), TokenHandlingResult::USED_TO_START_TRANSACTION);
    EXPECT_TRUE(this->auth_receiver->get_authorization(0));
    EXPECT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief An inserted cable makes its EVSE unavailable for global reservations; removing it drops the reserved status
/// of the EVSE that was needed to fulfill them
TEST_F(AuthTest, test_cable_removed_updates_reserved_evses) {
    this->auth_handler->set_selection_triggers({SelectionTrigger::EVConnected, SelectionTrigger::EVSECableInserted});
    std::vector<int> reserved;
    std::vector<int> dropped;
    this->auth_handler->register_reserved_callback(
        [&reserved](const std::optional<int>& evse_id, const int&, const std::optional<Reservation>&) {
            if (evse_id.has_value()) {
                reserved.push_back(evse_id.value());
            }
            return true;
        });
    this->auth_handler->register_reservation_cancelled_callback(
        [&dropped](const std::optional<int32_t> evse_id, const int32_t, const ReservationEndReason, const bool) {
            if (evse_id.has_value()) {
                dropped.push_back(evse_id.value());
            }
        });

    this->auth_handler->handle_session_event(1, get_session_event(SessionEventEnum::EVSECableInserted));
    Reservation reservation;
    reservation.reservation_id = 1;
    reservation.id_token = VALID_TOKEN_2;
    reservation.expiry_time = Everest::Date::to_rfc3339(date::utc_clock::now() + std::chrono::hours(1));
    ASSERT_EQ(this->auth_handler->place_reservation(reservation), ReservationResult::Accepted);
    ASSERT_THAT(reserved, ElementsAre(2));
    ASSERT_TRUE(dropped.empty());

    this->auth_handler->handle_session_event(1, get_session_event(SessionEventEnum::EVSECableRemoved));
    EXPECT_THAT(dropped, ElementsAre(2));
}

/// \brief Test if state permanent fault leads to not provide authorization
TEST_F(AuthTest, test_faulted_state) {
    TokenHandlingResult result1;
    TokenHandlingResult result2;

    std::thread t1([this]() { this->auth_handler->handle_permanent_fault_raised(1, 1); });
    std::thread t2([this]() { this->auth_handler->handle_permanent_fault_raised(2, 1); });
    std::thread t3([this]() { this->auth_handler->handle_permanent_fault_raised(2, 2); });

    t1.join();
    t2.join();
    t3.join();

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken provided_token_2 = get_provided_token(VALID_TOKEN_2, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Processing));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Rejected));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Rejected));

    std::thread t4([this, provided_token_1, &result1]() { result1 = this->auth_handler->on_token(provided_token_1); });
    std::thread t5([this, provided_token_2, &result2]() { result2 = this->auth_handler->on_token(provided_token_2); });

    t4.join();
    t5.join();

    ASSERT_TRUE(result1 == TokenHandlingResult::NO_CONNECTOR_AVAILABLE);
    ASSERT_TRUE(result2 == TokenHandlingResult::NO_CONNECTOR_AVAILABLE);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test if transaction can be stopped by swiping the card twice
TEST_F(AuthTest, test_transaction_finish) {

    TokenHandlingResult result1;
    TokenHandlingResult result2;

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken provided_token_2 = get_provided_token(VALID_TOKEN_2, connectors);

    SessionEvent session_event1 = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);

    SessionEvent session_event2 = get_transaction_started_event(provided_token_1);
    SessionEvent session_event3 = get_transaction_started_event(provided_token_2);

    std::thread t1([this, session_event1]() { this->auth_handler->handle_session_event(1, session_event1); });
    std::thread t2([this, session_event1]() { this->auth_handler->handle_session_event(2, session_event1); });

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing))
        .Times(2);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Processing))
        .Times(2);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted))
        .Times(1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Accepted))
        .Times(1);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::UsedToStart))
        .Times(1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::UsedToStop))
        .Times(1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::UsedToStart))
        .Times(1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::UsedToStop))
        .Times(1);

    std::thread t3([this, provided_token_1, &result1]() { result1 = this->auth_handler->on_token(provided_token_1); });
    std::thread t4([this, provided_token_2, &result2]() { result2 = this->auth_handler->on_token(provided_token_2); });
    t1.join();
    t2.join();
    t3.join();
    t4.join();

    std::thread t5([this, session_event2]() { this->auth_handler->handle_session_event(1, session_event2); });
    std::thread t6([this, session_event3]() { this->auth_handler->handle_session_event(2, session_event3); });

    t5.join();
    t6.join();

    ASSERT_TRUE(result1 == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(result2 == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_TRUE(this->auth_receiver->get_authorization(1));

    std::thread t7([this, provided_token_1, &result1]() { result1 = this->auth_handler->on_token(provided_token_1); });
    std::thread t8([this, provided_token_2, &result2]() { result2 = this->auth_handler->on_token(provided_token_2); });

    t7.join();
    t8.join();

    ASSERT_TRUE(result1 == TokenHandlingResult::USED_TO_STOP_TRANSACTION);
    ASSERT_TRUE(result2 == TokenHandlingResult::USED_TO_STOP_TRANSACTION);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test if transaction can be finished with parent_id when prioritize_authorization_over_stopping_transaction is
/// false
TEST_F(AuthTest, test_parent_id_finish) {

    TokenHandlingResult result;

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken provided_token_2 = get_provided_token(VALID_TOKEN_3, connectors);

    SessionEvent session_event1 = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);

    this->auth_handler->handle_session_event(1, session_event1);

    SessionEvent session_event2 = get_transaction_started_event(provided_token_1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Processing));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::UsedToStop));
    // swipe VALID_TOKEN_1
    std::thread t2([this, provided_token_1, &result]() { result = this->auth_handler->on_token(provided_token_1); });
    std::thread t3([this, session_event2]() { this->auth_handler->handle_session_event(1, session_event2); });

    t2.join();
    t3.join();

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));

    // swipe VALID_TOKEN_3 to finish transaction
    std::thread t4([this, provided_token_2, &result]() { result = this->auth_handler->on_token(provided_token_2); });

    t4.join();

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_STOP_TRANSACTION);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test that a token resolved as already in process via its parent_id_token is released afterwards and can stop
/// the transaction once it has started
TEST_F(AuthTest, test_parent_id_already_in_process_releases_token) {
    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken provided_token_2 = get_provided_token(VALID_TOKEN_3, connectors);

    const SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(1, session_event);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Processing))
        .Times(2);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::UsedToStop));

    auto result = this->auth_handler->on_token(provided_token_1);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);

    // VALID_TOKEN_3 shares the parent_id_token of the authorization on evse#1 that has no transaction yet
    result = this->auth_handler->on_token(provided_token_2);
    ASSERT_TRUE(result == TokenHandlingResult::ALREADY_IN_PROCESS);

    this->auth_handler->handle_session_event(1, get_transaction_started_event(provided_token_1));

    result = this->auth_handler->on_token(provided_token_2);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_STOP_TRANSACTION);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test if transaction doesnt finish with parent_id when prioritize_authorization_over_stopping_transaction is
/// true. Instead: Authorization should be given to connector#2
TEST_F(AuthTest, test_parent_id_no_finish) {

    TokenHandlingResult result;

    // this changes the behavior compared to previous test
    this->auth_handler->set_prioritize_authorization_over_stopping_transaction(true);

    SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);

    std::thread t1([this, session_event]() { this->auth_handler->handle_session_event(1, session_event); });

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken provided_token_2 = get_provided_token(VALID_TOKEN_3, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Processing));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Accepted));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::UsedToStart));
    // swipe VALID_TOKEN_1
    std::thread t2([this, provided_token_1, &result]() { result = this->auth_handler->on_token(provided_token_1); });

    t1.join();
    t2.join();

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));

    // swipe VALID_TOKEN_3. This does not finish transaction but will provide authorization to connector#2 after plugin
    std::thread t3([this, provided_token_2, &result]() { result = this->auth_handler->on_token(provided_token_2); });
    std::thread t4([this, session_event]() { this->auth_handler->handle_session_event(2, session_event); });

    t3.join();
    t4.join();

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_TRUE(this->auth_receiver->get_authorization(1));
}

/// \brief Test if transaction doesnt finish with parent_id when prioritize_authorization_over_stopping_transaction is
/// true. Instead: Authorization should be given to connector#2
TEST_F(AuthTest, test_parent_id_finish_because_no_available_connector) {

    TokenHandlingResult result;

    this->auth_handler->set_prioritize_authorization_over_stopping_transaction(true);

    SessionEvent session_event_1 = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);

    std::thread t1([this, session_event_1]() { this->auth_handler->handle_session_event(1, session_event_1); });
    std::thread t2([this]() {
        this->auth_handler->handle_permanent_fault_raised(2, 1);
        this->auth_handler->handle_permanent_fault_raised(2, 2);
    });

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken provided_token_2 = get_provided_token(VALID_TOKEN_3, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Processing));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::UsedToStop));

    // swipe VALID_TOKEN_1
    std::thread t3([this, provided_token_1, &result]() { result = this->auth_handler->on_token(provided_token_1); });

    t1.join();
    t2.join();
    t3.join();

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);

    SessionEvent session_event_3 = get_transaction_started_event(provided_token_1);
    std::thread t4([this, session_event_3]() { this->auth_handler->handle_session_event(1, session_event_3); });

    t4.join();

    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));

    // swipe VALID_TOKEN_3. This does finish transaction because no connector is available
    std::thread t5([this, provided_token_2, &result]() { result = this->auth_handler->on_token(provided_token_2); });

    t5.join();

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_STOP_TRANSACTION);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test if transaction doesnt finish with parent_id when prioritize_authorization_over_stopping_transaction is
/// true. Instead: Authorization should be given to connector#2
TEST_F(AuthTest, test_parent_id_finish_because_no_available_connector_2) {
    // Same test as above, but now the other evse is set to faulted.
    TokenHandlingResult result;

    this->auth_handler->set_prioritize_authorization_over_stopping_transaction(true);

    SessionEvent session_event_1 = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);

    std::thread t1([this, session_event_1]() { this->auth_handler->handle_session_event(2, session_event_1); });
    std::thread t2([this]() { this->auth_handler->handle_permanent_fault_raised(1, 1); });

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken provided_token_2 = get_provided_token(VALID_TOKEN_3, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Processing));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::UsedToStop));

    // swipe VALID_TOKEN_1
    std::thread t3([this, provided_token_1, &result]() { result = this->auth_handler->on_token(provided_token_1); });

    t1.join();
    t2.join();
    t3.join();

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);

    SessionEvent session_event_3 = get_transaction_started_event(provided_token_1);
    std::thread t4([this, session_event_3]() { this->auth_handler->handle_session_event(2, session_event_3); });

    t4.join();

    ASSERT_TRUE(this->auth_receiver->get_authorization(1));
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));

    // swipe VALID_TOKEN_3. This does finish transaction because no connector is available
    std::thread t5([this, provided_token_2, &result]() { result = this->auth_handler->on_token(provided_token_2); });

    t5.join();

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_STOP_TRANSACTION);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test if a reservation can be placed
TEST_F(AuthTest, test_reservation) {
    Reservation reservation;
    reservation.evse_id = 1;
    reservation.id_token = VALID_TOKEN_1;
    reservation.reservation_id = 1;
    reservation.connector_type = types::evse_manager::ConnectorTypeEnum::cCCS2;
    reservation.expiry_time = Everest::Date::to_rfc3339((date::utc_clock::now() + std::chrono::hours(1)));

    const auto reservation_result = this->auth_handler->handle_reservation(reservation);

    ASSERT_EQ(reservation_result, ReservationResult::Accepted);
}

class AuthReservationTest : public AuthTest {
protected:
    StrictMock<MockFunction<bool(const std::optional<int>& evse_id, const int& reservation_id,
                                 const std::optional<Reservation>& reservation)>>
        mock_reserved_callback;
    StrictMock<MockFunction<void(const std::optional<int32_t>& evse_id, const int32_t reservation_id,
                                 const ReservationEndReason reason, const bool send_reservation_update)>>
        mock_reservation_cancelled_callback;

    void SetUp() override {
        AuthTest::SetUp();
        this->auth_handler->register_reserved_callback(this->mock_reserved_callback.AsStdFunction());
        this->auth_handler->register_reservation_cancelled_callback(
            this->mock_reservation_cancelled_callback.AsStdFunction());
    }

    static Reservation make_reservation(const std::optional<int32_t> evse_id, const std::string& id_token,
                                        const int32_t reservation_id = 1) {
        Reservation reservation;
        reservation.evse_id = evse_id;
        reservation.id_token = id_token;
        reservation.reservation_id = reservation_id;
        reservation.connector_type = types::evse_manager::ConnectorTypeEnum::cCCS2;
        reservation.expiry_time = Everest::Date::to_rfc3339((date::utc_clock::now() + std::chrono::hours(1)));
        return reservation;
    }
};

/// \brief Test that placing an evse specific reservation passes its details to the reserved callback
TEST_F(AuthReservationTest, place_reservation_passes_details) {
    auto reservation = make_reservation(1, VALID_TOKEN_1);
    reservation.parent_id_token = PARENT_ID_TOKEN;

    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(1), 1, Optional(reservation)))
        .WillOnce(Return(true));
    EXPECT_EQ(this->auth_handler->place_reservation(reservation), ReservationResult::Accepted);
}

/// \brief Test that a reservation not bound to an evse passes no details to the reserved callback
TEST_F(AuthReservationTest, place_global_reservation_passes_no_details) {
    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(), 1, Eq(std::nullopt))).WillOnce(Return(true));
    EXPECT_EQ(this->auth_handler->place_reservation(make_reservation(std::nullopt, VALID_TOKEN_1)),
              ReservationResult::Accepted);
}

/// \brief Test that replacing a reservation on the same evse passes the new details and cancels nothing
TEST_F(AuthReservationTest, place_reservation_replacing_on_same_evse) {
    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(1), 1, _)).WillOnce(Return(true));
    ASSERT_EQ(this->auth_handler->place_reservation(make_reservation(1, VALID_TOKEN_1)), ReservationResult::Accepted);

    const auto replacing = make_reservation(1, VALID_TOKEN_2);
    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(1), 1, Optional(replacing)))
        .WillOnce(Return(true));
    EXPECT_EQ(this->auth_handler->place_reservation(replacing), ReservationResult::Accepted);
}

/// \brief Test that replacing a reservation on another evse cancels it on the evse it was on
TEST_F(AuthReservationTest, place_reservation_replacing_on_other_evse_cancels_replaced) {
    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(1), 1, _)).WillOnce(Return(true));
    ASSERT_EQ(this->auth_handler->place_reservation(make_reservation(1, VALID_TOKEN_1)), ReservationResult::Accepted);

    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(2), 1, _)).WillOnce(Return(true));
    EXPECT_CALL(this->mock_reservation_cancelled_callback,
                Call(std::optional<int32_t>(1), 1, ReservationEndReason::Cancelled, false));
    EXPECT_EQ(this->auth_handler->place_reservation(make_reservation(2, VALID_TOKEN_2)), ReservationResult::Accepted);
}

/// \brief Test that a replacing reservation refused by the EvseManager cancels the replaced one there
TEST_F(AuthReservationTest, place_reservation_replacing_refused_cancels_replaced) {
    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(1), 1, _)).WillOnce(Return(true));
    ASSERT_EQ(this->auth_handler->place_reservation(make_reservation(1, VALID_TOKEN_1)), ReservationResult::Accepted);

    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(1), 1, _)).WillOnce(Return(false));
    EXPECT_CALL(this->mock_reservation_cancelled_callback,
                Call(std::optional<int32_t>(1), 1, ReservationEndReason::Cancelled, false));
    EXPECT_EQ(this->auth_handler->place_reservation(make_reservation(1, VALID_TOKEN_2)), ReservationResult::Rejected);
}

/// \brief Test that a replacing reservation that can not be placed cancels the replaced one at its evse
TEST_F(AuthReservationTest, place_reservation_replacing_not_placed_cancels_replaced) {
    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(1), 1, _)).WillOnce(Return(true));
    ASSERT_EQ(this->auth_handler->place_reservation(make_reservation(1, VALID_TOKEN_1)), ReservationResult::Accepted);
    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(2), 2, _)).WillOnce(Return(true));
    ASSERT_EQ(this->auth_handler->place_reservation(make_reservation(2, VALID_TOKEN_2, 2)),
              ReservationResult::Accepted);

    EXPECT_CALL(this->mock_reservation_cancelled_callback,
                Call(std::optional<int32_t>(1), 1, ReservationEndReason::Cancelled, false));
    EXPECT_EQ(this->auth_handler->place_reservation(make_reservation(2, VALID_TOKEN_3)), ReservationResult::Occupied);
}

/// \brief Test that a reservation moved to another evse releases its evse before the new one is reserved, so a global
/// reservation that needs the released evse can claim it
TEST_F(AuthReservationTest, place_reservation_moved_releases_evse_for_global_reservation) {
    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(1), 1, _)).WillOnce(Return(true));
    ASSERT_EQ(this->auth_handler->place_reservation(make_reservation(1, VALID_TOKEN_1)), ReservationResult::Accepted);
    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(), 9, Eq(std::nullopt))).WillOnce(Return(true));
    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(2), -1, Eq(std::nullopt))).WillOnce(Return(true));
    ASSERT_EQ(this->auth_handler->place_reservation(make_reservation(std::nullopt, VALID_TOKEN_2, 9)),
              ReservationResult::Accepted);

    testing::InSequence sequence;
    EXPECT_CALL(this->mock_reservation_cancelled_callback,
                Call(std::optional<int32_t>(1), 1, ReservationEndReason::Cancelled, false));
    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(1), -1, Eq(std::nullopt))).WillOnce(Return(true));
    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(2), 1, _)).WillOnce(Return(true));
    EXPECT_EQ(this->auth_handler->place_reservation(make_reservation(2, VALID_TOKEN_1)), ReservationResult::Accepted);
}

/// \brief Test that a reservation cancelled while the EvseManager is being reserved is cancelled there afterwards
TEST_F(AuthReservationTest, place_reservation_cancelled_while_reserving_is_cancelled_at_evse_manager) {
    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(1), 1, _))
        .WillOnce(
            Invoke([this](const std::optional<int>&, const int& reservation_id, const std::optional<Reservation>&) {
                this->auth_handler->handle_cancel_reservation(reservation_id);
                return true;
            }));
    EXPECT_CALL(this->mock_reservation_cancelled_callback,
                Call(std::optional<int32_t>(1), 1, ReservationEndReason::Cancelled, false));
    EXPECT_EQ(this->auth_handler->place_reservation(make_reservation(1, VALID_TOKEN_1)), ReservationResult::Accepted);
}

/// \brief Test that a replacing reservation rejected before the replaced one is dropped leaves it in place
TEST_F(AuthReservationTest, place_reservation_rejected_keeps_replaced) {
    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(1), 1, _)).WillOnce(Return(true));
    ASSERT_EQ(this->auth_handler->place_reservation(make_reservation(1, VALID_TOKEN_1)), ReservationResult::Accepted);

    auto expired = make_reservation(1, VALID_TOKEN_2);
    expired.expiry_time = Everest::Date::to_rfc3339((date::utc_clock::now() - std::chrono::hours(1)));
    EXPECT_EQ(this->auth_handler->place_reservation(expired), ReservationResult::Rejected);

    std::string id_token = VALID_TOKEN_1;
    std::optional<std::string> no_group_id_token;
    EXPECT_EQ(this->auth_handler->handle_reservation_exists(id_token, 1, no_group_id_token),
              ReservationCheckStatus::ReservedForToken);
}

/// \brief Test that reservation_exists checks the requested evse and not evse 1
TEST_F(AuthTest, test_reservation_exists_checks_requested_evse) {
    Reservation reservation;
    reservation.evse_id = 2;
    reservation.id_token = VALID_TOKEN_1;
    reservation.reservation_id = 1;
    reservation.connector_type = types::evse_manager::ConnectorTypeEnum::cCCS2;
    reservation.expiry_time = Everest::Date::to_rfc3339((date::utc_clock::now() + std::chrono::hours(1)));
    ASSERT_EQ(this->auth_handler->handle_reservation(reservation), ReservationResult::Accepted);

    std::string other_token = VALID_TOKEN_2;
    std::optional<std::string> no_group_id_token;
    EXPECT_EQ(this->auth_handler->handle_reservation_exists(other_token, 2, no_group_id_token),
              ReservationCheckStatus::ReservedForOtherToken);
    EXPECT_EQ(this->auth_handler->handle_reservation_exists(other_token, 1, no_group_id_token),
              ReservationCheckStatus::NotReserved);
}

/// \brief Test that reservation_exists does not report an unreserved evse as reserved when evse 1 is reserved
TEST_F(AuthTest, test_reservation_exists_unreserved_evse_while_evse_1_reserved) {
    Reservation reservation;
    reservation.evse_id = 1;
    reservation.id_token = VALID_TOKEN_1;
    reservation.reservation_id = 1;
    reservation.connector_type = types::evse_manager::ConnectorTypeEnum::cCCS2;
    reservation.expiry_time = Everest::Date::to_rfc3339((date::utc_clock::now() + std::chrono::hours(1)));
    ASSERT_EQ(this->auth_handler->handle_reservation(reservation), ReservationResult::Accepted);

    std::string other_token = VALID_TOKEN_2;
    std::optional<std::string> no_group_id_token;
    EXPECT_EQ(this->auth_handler->handle_reservation_exists(other_token, 2, no_group_id_token),
              ReservationCheckStatus::NotReserved);
}

/// \brief Test if a reservation cannot be placed if expiry_time is in the past
TEST_F(AuthTest, test_reservation_in_past) {
    Reservation reservation;
    reservation.evse_id = 1;
    reservation.id_token = VALID_TOKEN_1;
    reservation.reservation_id = 1;
    reservation.connector_type = types::evse_manager::ConnectorTypeEnum::cCCS2;
    reservation.expiry_time = Everest::Date::to_rfc3339((date::utc_clock::now() - std::chrono::hours(1)));

    const auto reservation_result = this->auth_handler->handle_reservation(reservation);

    ASSERT_EQ(reservation_result, ReservationResult::Rejected);
}

/// \brief Test if a token that is not reserved gets rejected and a token that is reserved gets accepted
TEST_F(AuthTest, test_reservation_with_authorization) {

    TokenHandlingResult result;

    Reservation reservation;
    reservation.evse_id = 1;
    reservation.id_token = VALID_TOKEN_2;
    reservation.reservation_id = 1;
    reservation.connector_type = types::evse_manager::ConnectorTypeEnum::cCCS2;
    reservation.expiry_time = Everest::Date::to_rfc3339(date::utc_clock::now() + std::chrono::hours(1));

    const auto reservation_result = this->auth_handler->handle_reservation(reservation);

    ASSERT_EQ(reservation_result, ReservationResult::Accepted);

    SessionEvent session_event_1;
    session_event_1.event = SessionEventEnum::ReservationStart;
    std::thread t1([this, session_event_1]() { this->auth_handler->handle_session_event(1, session_event_1); });

    t1.join();

    SessionEvent session_event_2 = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);

    std::thread t2([this, session_event_2]() { this->auth_handler->handle_session_event(1, session_event_2); });

    t2.join();

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken provided_token_2 = get_provided_token(VALID_TOKEN_2, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Processing));

    // In general the token gets accepted but the connector that was picked up by the user is reserved, therefore it's
    // rejected afterwards
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Rejected));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::UsedToStart));
    // this token is not valid for the reservation
    std::thread t3([this, provided_token_1, &result]() { result = this->auth_handler->on_token(provided_token_1); });
    t3.join();

    ASSERT_EQ(result, TokenHandlingResult::REJECTED);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));

    // this token is valid for the reservation
    std::thread t4([this, provided_token_2, &result]() { result = this->auth_handler->on_token(provided_token_2); });
    t4.join();

    ASSERT_EQ(result, TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test if a token that is not reserved gets rejected when it is not possible to charge because of global
///        reservations.
TEST_F(AuthTest, test_reservation_with_authorization_global_reservations) {
    TokenHandlingResult result;

    Reservation reservation;
    reservation.id_token = VALID_TOKEN_2;
    reservation.reservation_id = 1;
    reservation.connector_type = types::evse_manager::ConnectorTypeEnum::sType2;
    reservation.expiry_time = Everest::Date::to_rfc3339(date::utc_clock::now() + std::chrono::hours(1));

    const auto reservation_result = this->auth_handler->handle_reservation(reservation);

    ASSERT_EQ(reservation_result, ReservationResult::Accepted);

    SessionEvent session_event_1;
    session_event_1.event = SessionEventEnum::ReservationStart;
    std::thread t1([this, session_event_1]() { this->auth_handler->handle_session_event(2, session_event_1); });

    t1.join();

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connectors);

    // Setup a promise to control execution order between threads (token shall be processed)
    std::promise<void> token_accepted;

    // In general the token gets accepted but the connector that was picked up by the user is the only one that has
    // the correct connector for the reservation so it can not be used as it has to be available for the one who
    // reserved it.
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted))
        .WillOnce([&token_accepted](const ProvidedIdToken&, TokenValidationStatus) { token_accepted.set_value(); });

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Rejected));

    // this token is not valid for the reservation
    std::thread t2([this, provided_token_1, &result]() { result = this->auth_handler->on_token(provided_token_1); });
    SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    std::thread t3([this, session_event, &token_accepted]() {
        // Bounded wait so a regression fails the test instead of hanging it.
        if (token_accepted.get_future().wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
            ADD_FAILURE() << "Token was never accepted, not sending the plug in event";
            return;
        }
        this->auth_handler->handle_session_event(2, session_event);
    });

    t2.join();
    t3.join();

    ASSERT_EQ(result, TokenHandlingResult::REJECTED);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test if a token that is not reserved gets rejected when it is not possible to charge because of global
///        reservations.
TEST_F(AuthTest, test_reservation_with_authorization_global_reservations_2) {
    TokenHandlingResult result;

    // Make two global reservations.

    Reservation reservation;
    reservation.id_token = VALID_TOKEN_2;
    reservation.reservation_id = 1;
    reservation.connector_type = types::evse_manager::ConnectorTypeEnum::cCCS2;
    reservation.expiry_time = Everest::Date::to_rfc3339(date::utc_clock::now() + std::chrono::hours(1));

    const auto reservation_result = this->auth_handler->handle_reservation(reservation);

    ASSERT_EQ(reservation_result, ReservationResult::Accepted);

    reservation.reservation_id = 2;
    reservation.id_token = VALID_TOKEN_1;
    const auto reservation_result2 = this->auth_handler->handle_reservation(reservation);
    ASSERT_EQ(reservation_result2, ReservationResult::Accepted);

    SessionEvent session_event_1;
    session_event_1.event = SessionEventEnum::ReservationStart;
    std::thread t1([this, session_event_1]() { this->auth_handler->handle_session_event(2, session_event_1); });

    t1.join();

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token_3 = get_provided_token(VALID_TOKEN_3, connectors);

    // There are two global reservations and two evse's, so  no evse is available.
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_3.id_token), TokenValidationStatus::Processing));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_3.id_token), TokenValidationStatus::Rejected));

    // this token is not valid for the reservation
    std::thread t2([this, provided_token_3, &result]() { result = this->auth_handler->on_token(provided_token_3); });
    SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::Authorized);
    std::thread t3([this, session_event]() { this->auth_handler->handle_session_event(2, session_event); });

    t2.join();
    t3.join();

    ASSERT_EQ(result, TokenHandlingResult::NO_CONNECTOR_AVAILABLE);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test complete happy event flow of a session
TEST_F(AuthTest, test_complete_event_flow) {

    TokenHandlingResult result;

    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);

    // events
    SessionEvent session_event_1 = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);

    SessionEvent session_event_2 = get_transaction_started_event(provided_token);

    SessionEvent session_event_3;
    session_event_3.event = SessionEventEnum::ChargingPausedEV;

    SessionEvent session_event_4;
    session_event_4.event = SessionEventEnum::ChargingStarted;

    SessionEvent session_event_5;
    session_event_5.event = SessionEventEnum::TransactionFinished;
    TransactionStarted transaction_finished_event;
    transaction_finished_event.meter_value.energy_Wh_import.total = 1000;
    transaction_finished_event.id_tag = provided_token;
    session_event_5.timestamp = Everest::Date::to_rfc3339(date::utc_clock::now());

    SessionEvent session_event_6;
    session_event_6.event = SessionEventEnum::SessionFinished;

    this->auth_handler->handle_session_event(1, session_event_1);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing))
        .Times(2);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted))
        .Times(2);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart))
        .Times(2);

    result = this->auth_handler->on_token(provided_token);

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));

    // wait for state machine to process session finished event
    this->auth_handler->handle_session_event(1, session_event_2);
    this->auth_handler->handle_session_event(1, session_event_3);
    this->auth_handler->handle_session_event(1, session_event_4);
    this->auth_handler->handle_session_event(1, session_event_5);
    this->auth_handler->handle_session_event(1, session_event_6);
    this->auth_receiver->reset();

    this->auth_handler->handle_session_event(1, session_event_1);
    result = this->auth_handler->on_token(provided_token);

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test if a token that is not reserved gets rejected and a parent_id_token that is reserved gets accepted
TEST_F(AuthTest, test_reservation_with_parent_id_tag) {

    TokenHandlingResult result;

    Reservation reservation;
    reservation.evse_id = 1;
    reservation.id_token = VALID_TOKEN_1;
    reservation.reservation_id = 1;
    reservation.parent_id_token.emplace(PARENT_ID_TOKEN);
    reservation.expiry_time = Everest::Date::to_rfc3339(date::utc_clock::now() + std::chrono::hours(1));

    const auto reservation_result = this->auth_handler->handle_reservation(reservation);

    ASSERT_EQ(reservation_result, ReservationResult::Accepted);

    SessionEvent session_event_1;
    session_event_1.event = SessionEventEnum::ReservationStart;
    std::thread t1([this, session_event_1]() { this->auth_handler->handle_session_event(1, session_event_1); });

    t1.join();

    SessionEvent session_event_2 = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);

    std::thread t2([this, session_event_2]() { this->auth_handler->handle_session_event(1, session_event_2); });

    t2.join();

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_2, connectors);
    ProvidedIdToken provided_token_2 = get_provided_token(VALID_TOKEN_3, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Processing));

    // In general the token gets accepted but the connector that was picked up by the user is reserved, therefore it's
    // rejected afterwards
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Rejected));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::UsedToStart));
    // this token is not valid for the reservation
    std::thread t3([this, provided_token_1, &result]() { result = this->auth_handler->on_token(provided_token_1); });
    t3.join();

    ASSERT_TRUE(result == TokenHandlingResult::REJECTED);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));

    // this token is valid for the reservation because the parent id tags match
    std::thread t4([this, provided_token_2, &result]() { result = this->auth_handler->on_token(provided_token_2); });
    t4.join();

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test if authorization is withdrawn after a timeout and new authorization is provided after the next swipe
TEST_F(AuthTest, test_authorization_timeout_and_reswipe) {

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing))
        .Times(2);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted))
        .Times(2);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::TimedOut))
        .Times(1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart))
        .Times(1);
    TokenHandlingResult result;
    std::thread t1([this, provided_token, &result]() { result = this->auth_handler->on_token(provided_token); });

    t1.join();
    ASSERT_TRUE(result == TokenHandlingResult::TIMEOUT);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));

    std::thread t2([this, provided_token, &result]() { result = this->auth_handler->on_token(provided_token); });

    SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);

    std::thread t3([this, session_event]() { this->auth_handler->handle_session_event(1, session_event); });

    t2.join();
    t3.join();

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
}

/// \brief Test if response is ALREADY_IN_PROCESS with authorization was provided but transaction has not yet been
/// started
TEST_F(AuthTest, test_authorization_without_transaction) {

    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing))
        .Times(2);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted))
        .Times(2);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart))
        .Times(2);
    TokenHandlingResult result;
    std::thread t1([this, provided_token, &result]() { result = this->auth_handler->on_token(provided_token); });
    t1.join();

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));

    std::thread t2([this, provided_token, &result]() { result = this->auth_handler->on_token(provided_token); });
    t2.join();

    ASSERT_TRUE(result == TokenHandlingResult::ALREADY_IN_PROCESS);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::TimedOut));

    // wait for timeout
    std::this_thread::sleep_for(std::chrono::seconds(CONNECTION_TIMEOUT + 1));

    std::thread t3([this, provided_token, &result]() { result = this->auth_handler->on_token(provided_token); });
    t3.join();

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
}

/// \brief Test that swiping a token again withdraws an authorization for which no transaction has been started yet
/// if deauthorize_on_reswipe is true
TEST_F(AuthTest, test_deauthorize_on_reswipe_withdraws_authorization_without_transaction) {
    this->auth_handler->set_deauthorize_on_reswipe(true);

    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Withdrawn));
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(0));

    TokenHandlingResult result;
    std::thread t1([this, provided_token, &result]() { result = this->auth_handler->on_token(provided_token); });
    t1.join();

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));

    std::thread t2([this, provided_token, &result]() { result = this->auth_handler->on_token(provided_token); });
    t2.join();

    ASSERT_TRUE(result == TokenHandlingResult::WITHDRAWN);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
}

/// \brief Test that withdrawing a pending authorization on reswipe never stops a transaction of the same token that
/// is active at an EVSE which is not referenced by the presented token
TEST_F(AuthTest, test_deauthorize_on_reswipe_does_not_stop_transaction_at_other_evse) {
    this->auth_handler->set_deauthorize_on_reswipe(true);
    this->auth_handler->set_stop_transaction_on_reswipe(false);

    ProvidedIdToken token_evse0 = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1});
    ProvidedIdToken token_evse1 = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{2});

    this->auth_handler->handle_session_event(
        1, get_session_started_event(types::evse_manager::StartSessionReason::EVConnected));
    EXPECT_CALL(mock_publish_token_validation_status_callback, Call(_, _)).Times(testing::AnyNumber());
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(1)).Times(1);
    EXPECT_CALL(mock_stop_transaction_callback, Call(_, _)).Times(0);

    ASSERT_TRUE(this->auth_handler->on_token(token_evse0) == TokenHandlingResult::USED_TO_START_TRANSACTION);
    this->auth_handler->handle_session_event(1, get_transaction_started_event(token_evse0));

    // no plug in at EVSE 2, so the authorization stays pending until the reswipe
    TokenHandlingResult result1;
    std::thread t1([this, token_evse1, &result1]() { result1 = this->auth_handler->on_token(token_evse1); });
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    TokenHandlingResult result2 = this->auth_handler->on_token(token_evse1);
    t1.join();

    ASSERT_TRUE(result2 == TokenHandlingResult::WITHDRAWN);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
}

/// \brief Test that swiping a token again interrupts the wait for a plug in if deauthorize_on_reswipe is true
TEST_F(AuthTest, test_deauthorize_on_reswipe_interrupts_wait_for_plug_in) {
    this->auth_handler->set_deauthorize_on_reswipe(true);

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Withdrawn));

    TokenHandlingResult first_result;
    TokenHandlingResult second_result;
    std::thread t1(
        [this, provided_token, &first_result]() { first_result = this->auth_handler->on_token(provided_token); });

    // let the first swipe reach the wait for a plug in, which is shorter than CONNECTION_TIMEOUT
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    std::thread t2(
        [this, provided_token, &second_result]() { second_result = this->auth_handler->on_token(provided_token); });
    t1.join();
    t2.join();

    ASSERT_TRUE(first_result == TokenHandlingResult::WITHDRAWN);
    ASSERT_TRUE(second_result == TokenHandlingResult::WITHDRAWN);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

class AuthRejectWhileWaitingTest : public AuthTest {
protected:
    void SetUp() override {
        AuthTest::SetUp();
        this->auth_handler->set_reject_tokens_while_waiting_for_plug_in(true);
        this->auth_handler->init_evse(3, 2, {Connector(1, types::evse_manager::ConnectorTypeEnum::cCCS2)});
        this->auth_receiver->add_evse_index(2);
        EXPECT_CALL(mock_publish_token_validation_status_callback, Call(_, _)).Times(testing::AnyNumber());
    }

    void expect_status(const ProvidedIdToken& token, TokenValidationStatus status) {
        EXPECT_CALL(mock_publish_token_validation_status_callback,
                    Call(Field(&ProvidedIdToken::id_token, token.id_token), status));
    }

    // Returns a future that becomes ready once \p token is accepted. The handler publishes Accepted while it holds
    // its mutex and releases the mutex only in the wait for a plug in, so every later call sees the token waiting.
    std::future<void> expect_accepted(const ProvidedIdToken& token) {
        auto accepted = std::make_shared<std::promise<void>>();
        EXPECT_CALL(mock_publish_token_validation_status_callback,
                    Call(Field(&ProvidedIdToken::id_token, token.id_token), TokenValidationStatus::Accepted))
            .WillOnce(testing::InvokeWithoutArgs([accepted]() { accepted->set_value(); }));
        return accepted->get_future();
    }

    std::thread present_and_wait_for_plug_in(const ProvidedIdToken& token, TokenHandlingResult& result) {
        auto accepted = this->expect_accepted(token);
        std::thread processing([this, token, &result]() { result = this->auth_handler->on_token(token); });
        EXPECT_EQ(accepted.wait_for(std::chrono::seconds(5)), std::future_status::ready);
        return processing;
    }

    void plug_in(int evse_id) {
        this->auth_handler->handle_session_event(
            evse_id, get_session_started_event(types::evse_manager::StartSessionReason::EVConnected));
    }
};

/// \brief Test that a valid token is rejected while another token waits for a plug in at the same evses, and that it
/// is accepted once the waiting token is assigned to an evse
TEST_F(AuthRejectWhileWaitingTest, test_token_for_awaited_evses_is_rejected) {
    const ProvidedIdToken token_a = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});
    const ProvidedIdToken token_b = get_provided_token(VALID_TOKEN_2, std::vector<int32_t>{1, 2});
    this->expect_status(token_b, TokenValidationStatus::Rejected);

    TokenHandlingResult result_a;
    std::thread processing_a = this->present_and_wait_for_plug_in(token_a, result_a);

    EXPECT_TRUE(this->auth_handler->on_token(token_b) == TokenHandlingResult::REJECTED);

    this->plug_in(1);
    processing_a.join();
    ASSERT_TRUE(result_a == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));

    ASSERT_TRUE(this->auth_handler->on_token(token_b) == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(1));
}

/// \brief Test that a token referencing a single evse is rejected if another token waits for a plug in at this evse
TEST_F(AuthRejectWhileWaitingTest, test_token_for_single_awaited_evse_is_rejected) {
    const ProvidedIdToken token_a = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});
    const ProvidedIdToken token_b = get_provided_token(VALID_TOKEN_2, std::vector<int32_t>{2});
    this->expect_status(token_b, TokenValidationStatus::Rejected);

    TokenHandlingResult result_a;
    std::thread processing_a = this->present_and_wait_for_plug_in(token_a, result_a);

    EXPECT_TRUE(this->auth_handler->on_token(token_b) == TokenHandlingResult::REJECTED);
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));

    this->plug_in(1);
    processing_a.join();
    ASSERT_TRUE(result_a == TokenHandlingResult::USED_TO_START_TRANSACTION);
}

/// \brief Test that a token is accepted if it references none of the evses another token waits for a plug in at
TEST_F(AuthRejectWhileWaitingTest, test_token_for_other_evse_is_accepted) {
    const ProvidedIdToken token_a = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});
    const ProvidedIdToken token_b = get_provided_token(VALID_TOKEN_2, std::vector<int32_t>{3});

    TokenHandlingResult result_a;
    std::thread processing_a = this->present_and_wait_for_plug_in(token_a, result_a);

    EXPECT_TRUE(this->auth_handler->on_token(token_b) == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(2));

    this->plug_in(1);
    processing_a.join();
    ASSERT_TRUE(result_a == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
}

/// \brief Test that a token of the same group is rejected like any other token if deauthorize_on_reswipe is false
TEST_F(AuthRejectWhileWaitingTest, test_token_of_same_group_is_rejected) {
    const ProvidedIdToken token_a = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});
    const ProvidedIdToken token_b = get_provided_token(VALID_TOKEN_3, std::vector<int32_t>{1, 2});
    this->expect_status(token_b, TokenValidationStatus::Rejected);

    TokenHandlingResult result_a;
    std::thread processing_a = this->present_and_wait_for_plug_in(token_a, result_a);

    EXPECT_TRUE(this->auth_handler->on_token(token_b) == TokenHandlingResult::REJECTED);

    this->plug_in(1);
    processing_a.join();
    ASSERT_TRUE(result_a == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test that a token of the same group still withdraws the authorization of the waiting token if
/// deauthorize_on_reswipe is true
TEST_F(AuthRejectWhileWaitingTest, test_token_of_same_group_withdraws_waiting_token) {
    this->auth_handler->set_deauthorize_on_reswipe(true);

    const ProvidedIdToken token_a = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});
    const ProvidedIdToken token_b = get_provided_token(VALID_TOKEN_3, std::vector<int32_t>{1, 2});
    this->expect_status(token_a, TokenValidationStatus::Withdrawn);
    this->expect_status(token_b, TokenValidationStatus::Withdrawn);

    TokenHandlingResult result_a;
    std::thread processing_a = this->present_and_wait_for_plug_in(token_a, result_a);

    EXPECT_TRUE(this->auth_handler->on_token(token_b) == TokenHandlingResult::WITHDRAWN);
    processing_a.join();

    ASSERT_TRUE(result_a == TokenHandlingResult::WITHDRAWN);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test that a master pass token still withdraws the authorization of a waiting token
TEST_F(AuthRejectWhileWaitingTest, test_master_pass_withdraws_waiting_token) {
    this->auth_handler->set_master_pass_group_id(PARENT_ID_TOKEN);

    const ProvidedIdToken token_a = get_provided_token(VALID_TOKEN_2, std::vector<int32_t>{1, 2});
    const ProvidedIdToken master_pass_token = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});
    this->expect_status(token_a, TokenValidationStatus::Withdrawn);
    this->expect_status(master_pass_token, TokenValidationStatus::Withdrawn);

    TokenHandlingResult result_a;
    std::thread processing_a = this->present_and_wait_for_plug_in(token_a, result_a);

    EXPECT_TRUE(this->auth_handler->on_token(master_pass_token) == TokenHandlingResult::WITHDRAWN);
    processing_a.join();

    ASSERT_TRUE(result_a == TokenHandlingResult::WITHDRAWN);
}

/// \brief Test that a token still stops its transaction while another token waits for a plug in
TEST_F(AuthRejectWhileWaitingTest, test_token_stops_transaction_while_other_token_waits) {
    const ProvidedIdToken token_a = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{2, 3});
    const ProvidedIdToken token_b = get_provided_token(VALID_TOKEN_2, std::vector<int32_t>{1});
    const ProvidedIdToken token_b_all_evses = get_provided_token(VALID_TOKEN_2);
    this->expect_status(token_b, TokenValidationStatus::UsedToStop);
    EXPECT_CALL(mock_stop_transaction_callback, Call(0, _));

    ASSERT_TRUE(this->auth_handler->on_token(token_b) == TokenHandlingResult::USED_TO_START_TRANSACTION);
    this->plug_in(1);
    this->auth_handler->handle_session_event(1, get_transaction_started_event(token_b));

    TokenHandlingResult result_a;
    std::thread processing_a = this->present_and_wait_for_plug_in(token_a, result_a);

    EXPECT_TRUE(this->auth_handler->on_token(token_b_all_evses) == TokenHandlingResult::USED_TO_STOP_TRANSACTION);

    this->plug_in(2);
    processing_a.join();
    ASSERT_TRUE(result_a == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(1));
}

/// \brief Test that tokens are validated in parallel and that of two tokens for the same evses the one that is
/// accepted first waits for the plug in
TEST_F(AuthRejectWhileWaitingTest, test_first_accepted_token_waits_for_plug_in) {
    std::promise<void> validation_of_a_entered;
    std::promise<void> validation_of_b_entered;
    std::promise<void> release_a;
    std::promise<void> release_b;
    std::shared_future<void> a_released = release_a.get_future().share();
    std::shared_future<void> b_released = release_b.get_future().share();
    this->auth_handler->register_validate_token_callback([&validation_of_a_entered, &validation_of_b_entered,
                                                          a_released,
                                                          b_released](const ProvidedIdToken& provided_token) {
        if (provided_token.id_token.value == VALID_TOKEN_1) {
            validation_of_a_entered.set_value();
            a_released.wait();
        } else {
            validation_of_b_entered.set_value();
            b_released.wait();
        }
        ValidationResult result;
        result.authorization_status = AuthorizationStatus::Accepted;
        return std::vector<ValidationResult>{result};
    });

    const ProvidedIdToken token_a = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});
    const ProvidedIdToken token_b = get_provided_token(VALID_TOKEN_2, std::vector<int32_t>{1, 2});
    this->expect_status(token_a, TokenValidationStatus::Rejected);
    auto b_accepted = this->expect_accepted(token_b);

    TokenHandlingResult result_a;
    TokenHandlingResult result_b;
    std::thread processing_a([this, token_a, &result_a]() { result_a = this->auth_handler->on_token(token_a); });
    ASSERT_EQ(validation_of_a_entered.get_future().wait_for(std::chrono::seconds(5)), std::future_status::ready);
    std::thread processing_b([this, token_b, &result_b]() { result_b = this->auth_handler->on_token(token_b); });
    ASSERT_EQ(validation_of_b_entered.get_future().wait_for(std::chrono::seconds(5)), std::future_status::ready);

    release_b.set_value();
    ASSERT_EQ(b_accepted.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    release_a.set_value();
    processing_a.join();
    ASSERT_TRUE(result_a == TokenHandlingResult::REJECTED);

    this->plug_in(1);
    processing_b.join();
    ASSERT_TRUE(result_b == TokenHandlingResult::USED_TO_START_TRANSACTION);
}

/// \brief Test that swiping a different token with the same parent id withdraws an authorization without transaction
/// if deauthorize_on_reswipe is true
TEST_F(AuthTest, test_deauthorize_on_reswipe_with_same_parent_id_withdraws_authorization) {
    this->auth_handler->set_deauthorize_on_reswipe(true);

    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken provided_token_3 = get_provided_token(VALID_TOKEN_3, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Withdrawn));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_3.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_3.id_token), TokenValidationStatus::Withdrawn));
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(0));

    TokenHandlingResult result;
    std::thread t1([this, provided_token_1, &result]() { result = this->auth_handler->on_token(provided_token_1); });
    t1.join();

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));

    std::thread t2([this, provided_token_3, &result]() { result = this->auth_handler->on_token(provided_token_3); });
    t2.join();

    ASSERT_TRUE(result == TokenHandlingResult::WITHDRAWN);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
}

/// \brief Test that swiping a different token with the same parent id interrupts the wait for a plug in if
/// deauthorize_on_reswipe is true
TEST_F(AuthTest, test_deauthorize_on_reswipe_with_same_parent_id_interrupts_wait_for_plug_in) {
    this->auth_handler->set_deauthorize_on_reswipe(true);

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken provided_token_3 = get_provided_token(VALID_TOKEN_3, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Withdrawn));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_3.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_3.id_token), TokenValidationStatus::Withdrawn));

    TokenHandlingResult first_result;
    TokenHandlingResult second_result;
    std::thread t1(
        [this, provided_token_1, &first_result]() { first_result = this->auth_handler->on_token(provided_token_1); });

    // let the first swipe reach the wait for a plug in, which is shorter than CONNECTION_TIMEOUT
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    std::thread t2(
        [this, provided_token_3, &second_result]() { second_result = this->auth_handler->on_token(provided_token_3); });
    t1.join();
    t2.join();

    ASSERT_TRUE(first_result == TokenHandlingResult::WITHDRAWN);
    ASSERT_TRUE(second_result == TokenHandlingResult::WITHDRAWN);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test that swiping a token again while it is still being validated is ignored if deauthorize_on_reswipe is
/// true
TEST_F(AuthTest, test_deauthorize_on_reswipe_ignores_reswipe_during_validation) {
    this->auth_handler->set_deauthorize_on_reswipe(true);
    this->auth_handler->register_validate_token_callback([](const ProvidedIdToken& provided_token) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        ValidationResult result;
        result.authorization_status = AuthorizationStatus::Accepted;
        return std::vector<ValidationResult>{result};
    });

    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(_)).Times(0);

    TokenHandlingResult first_result;
    TokenHandlingResult second_result;
    std::thread t1(
        [this, provided_token, &first_result]() { first_result = this->auth_handler->on_token(provided_token); });

    // second swipe while the first one is still in the validator
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    std::thread t2(
        [this, provided_token, &second_result]() { second_result = this->auth_handler->on_token(provided_token); });
    t1.join();
    t2.join();

    ASSERT_TRUE(first_result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(second_result == TokenHandlingResult::ALREADY_IN_PROCESS);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
}

/// \brief Test that swiping the parent id token of an authorization without transaction withdraws it if
/// deauthorize_on_reswipe is true
TEST_F(AuthTest, test_deauthorize_on_reswipe_with_parent_id_token_withdraws_authorization) {
    this->auth_handler->set_deauthorize_on_reswipe(true);

    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken parent_token = get_provided_token(PARENT_ID_TOKEN, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Withdrawn));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, parent_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, parent_token.id_token), TokenValidationStatus::Withdrawn));
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(0));
    EXPECT_CALL(mock_stop_transaction_callback, Call(_, _)).Times(0);

    auto result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));

    result = this->auth_handler->on_token(parent_token);
    ASSERT_TRUE(result == TokenHandlingResult::WITHDRAWN);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
}

/// \brief Test that a token of a type other than RFID or BankCard does not withdraw its authorization when presented
/// again, even if deauthorize_on_reswipe is true
TEST_F(AuthTest, test_deauthorize_on_reswipe_ignores_non_rfid_token) {
    this->auth_handler->set_deauthorize_on_reswipe(true);

    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);
    provided_token.authorization_type = types::authorization::AuthorizationType::OCPP;

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(_)).Times(0);

    auto result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);

    result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::ALREADY_IN_PROCESS);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
}

/// \brief Test that a token presented again in a different letter case withdraws the authorization if
/// deauthorize_on_reswipe is true
TEST_F(AuthTest, test_deauthorize_on_reswipe_is_case_insensitive) {
    this->auth_handler->set_deauthorize_on_reswipe(true);

    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken lower_case_token = get_provided_token("valid_rfid_1", connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Withdrawn));
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(0));

    auto result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);

    result = this->auth_handler->on_token(lower_case_token);
    ASSERT_TRUE(result == TokenHandlingResult::WITHDRAWN);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
}

/// \brief Fixture for reswipes while an authorization exists but no transaction has been started yet, with
/// deauthorize_on_reswipe disabled. Parameters: <plug in before swipe, stop_transaction_on_reswipe>
class AuthPendingReswipeTest : public AuthTest, public ::testing::WithParamInterface<std::tuple<bool, bool>> {
protected:
    const std::vector<int32_t> connectors{1, 2};

    void SetUp() override {
        AuthTest::SetUp();
        this->auth_handler->set_deauthorize_on_reswipe(false);
        this->auth_handler->set_stop_transaction_on_reswipe(std::get<1>(GetParam()));
    }

    /// Brings evse 1 into the state "authorized with VALID_TOKEN_1, no transaction yet", either by plugging in
    /// before or after the swipe
    void authorize_pending() {
        const auto token = get_provided_token(VALID_TOKEN_1, connectors);
        const auto plug_in = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
        TokenHandlingResult result;

        if (std::get<0>(GetParam())) {
            this->auth_handler->handle_session_event(1, plug_in);
            result = this->auth_handler->on_token(token);
        } else {
            std::thread swipe([this, token, &result]() { result = this->auth_handler->on_token(token); });
            // let the swipe reach the wait for a plug in
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            this->auth_handler->handle_session_event(1, plug_in);
            swipe.join();
        }

        ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
        ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    }

    void expect_first_swipe_published() {
        const auto id_token = get_provided_token(VALID_TOKEN_1).id_token;
        EXPECT_CALL(mock_publish_token_validation_status_callback,
                    Call(Field(&ProvidedIdToken::id_token, id_token), TokenValidationStatus::Processing));
        EXPECT_CALL(mock_publish_token_validation_status_callback,
                    Call(Field(&ProvidedIdToken::id_token, id_token), TokenValidationStatus::Accepted));
        EXPECT_CALL(mock_publish_token_validation_status_callback,
                    Call(Field(&ProvidedIdToken::id_token, id_token), TokenValidationStatus::UsedToStart));
    }
};

/// \brief Swiping the same token again is ignored while its authorization waits for a transaction
TEST_P(AuthPendingReswipeTest, same_token_is_ignored) {
    this->expect_first_swipe_published();
    EXPECT_CALL(mock_stop_transaction_callback, Call(_, _)).Times(0);
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(_)).Times(0);

    ASSERT_NO_FATAL_FAILURE(this->authorize_pending());

    const auto result = this->auth_handler->on_token(get_provided_token(VALID_TOKEN_1, connectors));
    ASSERT_TRUE(result == TokenHandlingResult::ALREADY_IN_PROCESS);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
}

/// \brief A different token sharing the parent id of the pending authorization is ignored as well
TEST_P(AuthPendingReswipeTest, token_with_same_parent_id_is_ignored) {
    const auto token_3 = get_provided_token(VALID_TOKEN_3, connectors);
    this->expect_first_swipe_published();
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, token_3.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_stop_transaction_callback, Call(_, _)).Times(0);
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(_)).Times(0);

    ASSERT_NO_FATAL_FAILURE(this->authorize_pending());

    const auto result = this->auth_handler->on_token(token_3);
    ASSERT_TRUE(result == TokenHandlingResult::ALREADY_IN_PROCESS);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
}

/// \brief Swiping a token whose id equals the parent id of the pending authorization is handled like a reswipe on
/// an active transaction: it reauthorizes if stop_transaction_on_reswipe is false, otherwise it requests a stop
TEST_P(AuthPendingReswipeTest, parent_id_token_handled_like_active_transaction) {
    const bool stop_on_reswipe = std::get<1>(GetParam());
    const auto parent_token = get_provided_token(PARENT_ID_TOKEN, connectors);
    this->expect_first_swipe_published();
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, parent_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, parent_token.id_token),
                     stop_on_reswipe ? TokenValidationStatus::UsedToStop : TokenValidationStatus::UsedToReauthorize));
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(_)).Times(0);
    if (stop_on_reswipe) {
        EXPECT_CALL(mock_stop_transaction_callback,
                    Call(0, Field(&StopTransactionRequest::reason, StopTransactionReason::Local)));
    } else {
        EXPECT_CALL(mock_stop_transaction_callback, Call(_, _)).Times(0);
    }

    ASSERT_NO_FATAL_FAILURE(this->authorize_pending());

    const auto result = this->auth_handler->on_token(parent_token);
    ASSERT_TRUE(result == (stop_on_reswipe ? TokenHandlingResult::USED_TO_STOP_TRANSACTION
                                           : TokenHandlingResult::USED_TO_REAUTHORIZE));
    ASSERT_TRUE(this->auth_receiver->get_authorization(0) == !stop_on_reswipe);
}

INSTANTIATE_TEST_SUITE_P(PlugInOrderAndStopOnReswipe, AuthPendingReswipeTest,
                         ::testing::Combine(::testing::Bool(), ::testing::Bool()),
                         [](const ::testing::TestParamInfo<std::tuple<bool, bool>>& info) {
                             return std::string(std::get<0>(info.param) ? "plug_in_first" : "swipe_first") +
                                    (std::get<1>(info.param) ? "_stop_on_reswipe" : "_no_stop_on_reswipe");
                         });

/// \brief Test if two transactions can be started for two succeeding plugins before two card swipes
TEST_F(AuthTest, test_two_transactions_start_stop) {

    TokenHandlingResult result1;
    TokenHandlingResult result2;
    TokenHandlingResult result3;
    TokenHandlingResult result4;

    SessionEvent session_event1 = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);

    std::thread t1([this, session_event1]() { this->auth_handler->handle_session_event(1, session_event1); });
    std::thread t2([this, session_event1]() { this->auth_handler->handle_session_event(2, session_event1); });

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken provided_token_2 = get_provided_token(VALID_TOKEN_2, connectors);

    SessionEvent session_event2 = get_transaction_started_event(provided_token_1);

    SessionEvent session_event3 = get_transaction_started_event(provided_token_2);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing))
        .Times(2);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Processing))
        .Times(2);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted))
        .Times(1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Accepted))
        .Times(1);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::UsedToStart))
        .Times(1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::UsedToStop))
        .Times(1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::UsedToStart))
        .Times(1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::UsedToStop))
        .Times(1);
    std::thread t3([this, provided_token_1, &result1]() { result1 = this->auth_handler->on_token(provided_token_1); });
    std::thread t4([this, provided_token_2, &result2]() { result2 = this->auth_handler->on_token(provided_token_2); });

    t1.join();
    t2.join();
    t3.join();
    t4.join();

    ASSERT_TRUE(result1 == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(result2 == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_TRUE(this->auth_receiver->get_authorization(1));

    std::thread t5([this, session_event2]() { this->auth_handler->handle_session_event(1, session_event2); });
    std::thread t6([this, session_event3]() { this->auth_handler->handle_session_event(2, session_event3); });

    t5.join();
    t6.join();

    std::thread t7([this, provided_token_2, &result3]() { result3 = this->auth_handler->on_token(provided_token_2); });
    std::thread t8([this, provided_token_1, &result4]() { result4 = this->auth_handler->on_token(provided_token_1); });

    t7.join();
    t8.join();

    ASSERT_TRUE(result3 == TokenHandlingResult::USED_TO_STOP_TRANSACTION);
    ASSERT_TRUE(result4 == TokenHandlingResult::USED_TO_STOP_TRANSACTION);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test PlugAndCharge
TEST_F(AuthTest, test_plug_and_charge) {

    const SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(1, session_event);

    ProvidedIdToken provided_token;
    provided_token.id_token = {VALID_TOKEN_1, types::authorization::IdTokenType::eMAID};
    provided_token.authorization_type = types::authorization::AuthorizationType::PlugAndCharge;
    provided_token.certificate.emplace("TestCertificate");

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart));
    const auto result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test PlugAndCharge
TEST_F(AuthTest, test_plug_and_charge_rejected) {

    // put authorization on evse so that we can check later if it was removed
    this->auth_receiver->authorize(0);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));

    const SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(1, session_event);

    ProvidedIdToken provided_token;
    provided_token.id_token = {INVALID_TOKEN, types::authorization::IdTokenType::eMAID};
    provided_token.authorization_type = types::authorization::AuthorizationType::PlugAndCharge;
    provided_token.certificate.emplace("TestCertificate");
    provided_token.connectors = {1, 2};

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Rejected));

    const auto result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::REJECTED);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test that a rejected token referencing an unknown evse only notifies the known evses
TEST_F(AuthTest, test_rejected_token_with_unknown_evse) {
    this->auth_receiver->authorize(0);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));

    const SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(1, session_event);

    const auto provided_token = get_provided_token(INVALID_TOKEN, std::vector<int32_t>{1, 99});

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Rejected));

    TokenHandlingResult result;
    ASSERT_NO_THROW(result = this->auth_handler->on_token(provided_token));
    ASSERT_TRUE(result == TokenHandlingResult::REJECTED);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test empty intersection of referenced connectors in provided token and in validation result
TEST_F(AuthTest, test_empty_intersection) {

    this->auth_handler->register_validate_token_callback([](const ProvidedIdToken& provided_token) {
        std::vector<ValidationResult> validation_results;
        const auto id_token = provided_token.id_token.value;

        std::vector<int> evse_ids{2};
        std::vector<int> evse_ids2{1, 2};

        ValidationResult result_1;
        result_1.authorization_status = AuthorizationStatus::Accepted;
        result_1.evse_ids.emplace(evse_ids);

        ValidationResult result_2;
        result_2.authorization_status = AuthorizationStatus::Accepted;
        result_2.evse_ids.emplace(evse_ids2);

        validation_results.push_back(result_1);
        validation_results.push_back(result_2);

        return validation_results;
    });

    const SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);

    this->auth_handler->handle_session_event(1, session_event);
    this->auth_handler->handle_session_event(2, session_event);

    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token;
    provided_token.id_token = {VALID_TOKEN_1, types::authorization::IdTokenType::eMAID};
    provided_token.authorization_type = types::authorization::AuthorizationType::PlugAndCharge;
    provided_token.certificate.emplace("TestCertificate");
    provided_token.connectors.emplace(connectors);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted))
        .Times(2);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart));

    const auto result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test that a token restricted to specific evses by the validation result is rejected on another referenced
/// evse that has an EV plugged in
TEST_F(AuthTest, test_validation_result_evse_ids_restrict_selected_evse) {
    this->auth_handler->register_validate_token_callback([](const ProvidedIdToken& /*provided_token*/) {
        ValidationResult result;
        result.authorization_status = AuthorizationStatus::Accepted;
        result.evse_ids.emplace(std::vector<int32_t>{2});
        return std::vector<ValidationResult>{result};
    });

    const SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(1, session_event);

    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Rejected));

    const auto result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::REJECTED);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

TEST_F(AuthTest, test_master_pass_group_id) {
    // set master group id to parent id token
    this->auth_handler->set_master_pass_group_id(PARENT_ID_TOKEN);
    // set_prioritize_authorization_over_stopping_transaction=false; otherwise token could be used for authorization of
    // another connector
    this->auth_handler->set_prioritize_authorization_over_stopping_transaction(false);
    const SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(1, session_event);
    auto provided_token = get_provided_token(PARENT_ID_TOKEN);

    // Test if group id token is not allowed to start transactions
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Rejected));

    auto result = this->auth_handler->on_token(provided_token);

    ASSERT_TRUE(result == TokenHandlingResult::REJECTED);

    provided_token = get_provided_token(VALID_TOKEN_2);
    provided_token.parent_id_token = std::nullopt;

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart));
    result = this->auth_handler->on_token(
        provided_token); // swipe token that gets accepted without parent id in validation result
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);

    // start transaction
    SessionEvent session_event2 = get_transaction_started_event(provided_token);

    provided_token.id_token = {VALID_TOKEN_1, types::authorization::IdTokenType::ISO14443};

    // check if group id token can stop transactions
    this->auth_handler->handle_session_event(1, session_event2);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStop));

    // second swipe to finish transaction
    result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_STOP_TRANSACTION);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

enum class MasterPassState {
    Idle,                    // No session event and no swipe before the master pass swipe
    SwipedWaitingForPlugIn,  // A token was swiped, but no EV is plugged in yet, so the swipe waits for a plug in
    PluggedInNotAuthorized,  // An EV is plugged in, but no token was swiped
    AuthorizedNoTransaction, // An EV is plugged in and a token authorized it, but no transaction has started
    TransactionActive,       // An EV is plugged in, authorized and its transaction has started
};

/// \brief Fixture for master pass swipes. Parameters: <prioritize_authorization_over_stopping_transaction,
/// stop_transaction_on_reswipe, deauthorize_on_reswipe, state of evse>. The master pass token must behave the same
/// for every combination of the settings.
class AuthMasterPassTest : public AuthTest,
                           public ::testing::WithParamInterface<std::tuple<bool, bool, bool, MasterPassState>> {
protected:
    const std::vector<int32_t> connectors{1, 2};

    void SetUp() override {
        AuthTest::SetUp();
        this->auth_handler->set_master_pass_group_id(PARENT_ID_TOKEN);
        this->auth_handler->set_prioritize_authorization_over_stopping_transaction(std::get<0>(GetParam()));
        this->auth_handler->set_stop_transaction_on_reswipe(std::get<1>(GetParam()));
        this->auth_handler->set_deauthorize_on_reswipe(std::get<2>(GetParam()));
    }

    std::thread waiting_swipe;
    TokenHandlingResult waiting_swipe_result{};
    std::promise<void> swipe_accepted;

    void TearDown() override {
        if (this->waiting_swipe.joinable()) {
            this->waiting_swipe.join();
        }
        AuthTest::TearDown();
    }

    MasterPassState state() const {
        return std::get<3>(GetParam());
    }

    void expect_token_published(const ProvidedIdToken& token, const std::vector<TokenValidationStatus>& statuses) {
        for (const auto status : statuses) {
            EXPECT_CALL(mock_publish_token_validation_status_callback,
                        Call(Field(&ProvidedIdToken::id_token, token.id_token), status));
        }
    }

    /// Brings evse 1 into the parameterized state using VALID_TOKEN_2
    void prepare_state(const ProvidedIdToken& token) {
        if (this->state() == MasterPassState::Idle) {
            return;
        }
        if (this->state() == MasterPassState::SwipedWaitingForPlugIn) {
            this->waiting_swipe =
                std::thread([this, token]() { this->waiting_swipe_result = this->auth_handler->on_token(token); });
            // the swipe holds the handler lock until it waits for the plug in, so the master pass swipe cannot overtake
            // it once the token is accepted
            ASSERT_EQ(this->swipe_accepted.get_future().wait_for(std::chrono::seconds(CONNECTION_TIMEOUT)),
                      std::future_status::ready);
            return;
        }
        this->auth_handler->handle_session_event(
            1, get_session_started_event(types::evse_manager::StartSessionReason::EVConnected));
        if (this->state() == MasterPassState::PluggedInNotAuthorized) {
            return;
        }

        const auto result = this->auth_handler->on_token(token);
        ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
        ASSERT_TRUE(this->auth_receiver->get_authorization(0));

        if (this->state() == MasterPassState::TransactionActive) {
            this->auth_handler->handle_session_event(1, get_transaction_started_event(token));
        }
    }
};

/// \brief A master pass token withdraws a pending authorization and stops an active transaction, independent of
/// prioritize_authorization_over_stopping_transaction, stop_transaction_on_reswipe and deauthorize_on_reswipe
TEST_P(AuthMasterPassTest, test_master_pass_token_stops_or_withdraws) {
    const auto first_token = get_provided_token(VALID_TOKEN_2, connectors);
    const auto master_pass_token = get_provided_token(VALID_TOKEN_1, connectors);

    if (this->state() == MasterPassState::AuthorizedNoTransaction ||
        this->state() == MasterPassState::TransactionActive) {
        this->expect_token_published(first_token, {TokenValidationStatus::Processing, TokenValidationStatus::Accepted,
                                                   TokenValidationStatus::UsedToStart});
    }

    if (this->state() == MasterPassState::SwipedWaitingForPlugIn) {
        this->expect_token_published(first_token,
                                     {TokenValidationStatus::Processing, TokenValidationStatus::Withdrawn});
        EXPECT_CALL(mock_publish_token_validation_status_callback,
                    Call(Field(&ProvidedIdToken::id_token, first_token.id_token), TokenValidationStatus::Accepted))
            .WillOnce(Invoke([this](const auto&, const auto&) { this->swipe_accepted.set_value(); }));
    }

    switch (this->state()) {
    case MasterPassState::Idle:
    case MasterPassState::PluggedInNotAuthorized:
        this->expect_token_published(master_pass_token,
                                     {TokenValidationStatus::Processing, TokenValidationStatus::UsedToStop});
        EXPECT_CALL(mock_stop_transaction_callback, Call(_, _)).Times(0);
        EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(_)).Times(0);
        break;
    case MasterPassState::SwipedWaitingForPlugIn:
        this->expect_token_published(master_pass_token,
                                     {TokenValidationStatus::Processing, TokenValidationStatus::Withdrawn});
        EXPECT_CALL(mock_stop_transaction_callback, Call(_, _)).Times(0);
        EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(_)).Times(0);
        break;
    case MasterPassState::AuthorizedNoTransaction:
        this->expect_token_published(first_token, {TokenValidationStatus::Withdrawn});
        this->expect_token_published(master_pass_token,
                                     {TokenValidationStatus::Processing, TokenValidationStatus::Withdrawn});
        EXPECT_CALL(mock_stop_transaction_callback, Call(_, _)).Times(0);
        EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(0)).Times(1);
        break;
    case MasterPassState::TransactionActive:
        this->expect_token_published(master_pass_token,
                                     {TokenValidationStatus::Processing, TokenValidationStatus::UsedToStop});
        EXPECT_CALL(mock_stop_transaction_callback,
                    Call(0, Field(&StopTransactionRequest::reason, StopTransactionReason::MasterPass)))
            .Times(1);
        EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(_)).Times(0);
        break;
    }

    ASSERT_NO_FATAL_FAILURE(this->prepare_state(first_token));

    const auto result = this->auth_handler->on_token(master_pass_token);

    if (this->waiting_swipe.joinable()) {
        this->waiting_swipe.join();
        ASSERT_TRUE(this->waiting_swipe_result == TokenHandlingResult::WITHDRAWN);
    }

    switch (this->state()) {
    case MasterPassState::Idle:
    case MasterPassState::PluggedInNotAuthorized:
    case MasterPassState::TransactionActive:
        ASSERT_TRUE(result == TokenHandlingResult::USED_TO_STOP_TRANSACTION);
        break;
    case MasterPassState::SwipedWaitingForPlugIn:
    case MasterPassState::AuthorizedNoTransaction:
        ASSERT_TRUE(result == TokenHandlingResult::WITHDRAWN);
        break;
    }
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

INSTANTIATE_TEST_SUITE_P(
    AllSettingsAndStates, AuthMasterPassTest,
    ::testing::Combine(::testing::Bool(), ::testing::Bool(), ::testing::Bool(),
                       ::testing::Values(MasterPassState::Idle, MasterPassState::SwipedWaitingForPlugIn,
                                         MasterPassState::PluggedInNotAuthorized,
                                         MasterPassState::AuthorizedNoTransaction, MasterPassState::TransactionActive)),
    [](const ::testing::TestParamInfo<AuthMasterPassTest::ParamType>& info) {
        const char* state = "";
        switch (std::get<3>(info.param)) {
        case MasterPassState::Idle:
            state = "idle";
            break;
        case MasterPassState::SwipedWaitingForPlugIn:
            state = "swipedWaitingForPlugIn";
            break;
        case MasterPassState::PluggedInNotAuthorized:
            state = "pluggedInNotAuthorized";
            break;
        case MasterPassState::AuthorizedNoTransaction:
            state = "authorizedNoTransaction";
            break;
        case MasterPassState::TransactionActive:
            state = "transactionActive";
            break;
        }
        return std::string(std::get<0>(info.param) ? "prioritizeAuth" : "prioritizeStop") +
               (std::get<1>(info.param) ? "_stopOnReswipe" : "_noStopOnReswipe") +
               (std::get<2>(info.param) ? "_deauthOnReswipe" : "_noDeauthOnReswipe") + "_" + state;
    });

/// \brief Test that a token of a type other than RFID or BankCard does not withdraw the authorization of a token
/// sharing its parent id, even if deauthorize_on_reswipe is true
TEST_F(AuthTest, test_deauthorize_on_reswipe_ignores_non_rfid_token_with_same_parent_id) {
    this->auth_handler->set_deauthorize_on_reswipe(true);

    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken provided_token_2 = get_provided_token(VALID_TOKEN_3, connectors);
    provided_token_2.authorization_type = types::authorization::AuthorizationType::OCPP;

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Rejected));
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(_)).Times(0);
    EXPECT_CALL(mock_stop_transaction_callback, Call(_, _)).Times(0);

    auto result = this->auth_handler->on_token(provided_token_1);
    ASSERT_EQ(result, TokenHandlingResult::USED_TO_START_TRANSACTION);

    result = this->auth_handler->on_token(provided_token_2);
    ASSERT_EQ(result, TokenHandlingResult::NO_CONNECTOR_AVAILABLE);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
}

/// \brief Test that swiping a token again at an evse it authorized without a transaction withdraws only that
/// authorization and does not stop the transaction the same token started at an evse the swipe does not reference
TEST_F(AuthTest, test_deauthorize_on_reswipe_keeps_transaction_at_unreferenced_evse) {
    this->auth_handler->set_deauthorize_on_reswipe(true);

    const ProvidedIdToken token_at_evse_1 = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1});
    const ProvidedIdToken token_at_evse_2 = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{2});

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, token_at_evse_1.id_token), TokenValidationStatus::Processing))
        .Times(2);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, token_at_evse_1.id_token), TokenValidationStatus::Accepted))
        .Times(2);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, token_at_evse_1.id_token), TokenValidationStatus::UsedToStart))
        .Times(2);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, token_at_evse_1.id_token), TokenValidationStatus::Withdrawn));
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(1));
    EXPECT_CALL(mock_stop_transaction_callback, Call(_, _)).Times(0);

    this->auth_handler->handle_session_event(
        1, get_session_started_event(types::evse_manager::StartSessionReason::EVConnected));
    auto result = this->auth_handler->on_token(token_at_evse_1);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    this->auth_handler->handle_session_event(1, get_transaction_started_event(token_at_evse_1));

    result = this->auth_handler->on_token(token_at_evse_2);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_TRUE(this->auth_receiver->get_authorization(1));

    result = this->auth_handler->on_token(token_at_evse_2);
    ASSERT_TRUE(result == TokenHandlingResult::WITHDRAWN);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test that swiping a token again at an evse that the swipe waiting for a plug in does not reference keeps
/// the waiting swipe pending
TEST_F(AuthTest, test_deauthorize_on_reswipe_keeps_pending_authorization_at_unreferenced_evse) {
    this->auth_receiver->add_evse_index(2);
    this->auth_handler->init_evse(3, 2, {Connector(1, types::evse_manager::ConnectorTypeEnum::cCCS2)});
    this->auth_handler->set_deauthorize_on_reswipe(true);

    const ProvidedIdToken waiting_token = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});
    const ProvidedIdToken token_at_evse_3 = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{3});

    std::promise<void> waiting_swipe_accepted;
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, waiting_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, waiting_token.id_token), TokenValidationStatus::Accepted))
        .WillOnce(Invoke([&waiting_swipe_accepted](const auto&, const auto&) { waiting_swipe_accepted.set_value(); }));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, waiting_token.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(_)).Times(0);
    EXPECT_CALL(mock_stop_transaction_callback, Call(_, _)).Times(0);

    TokenHandlingResult waiting_result{};
    std::thread waiting_swipe(
        [this, waiting_token, &waiting_result]() { waiting_result = this->auth_handler->on_token(waiting_token); });
    // the swipe holds the handler lock until it waits for the plug in, so the reswipe cannot overtake it once the
    // token is accepted
    EXPECT_EQ(waiting_swipe_accepted.get_future().wait_for(std::chrono::seconds(CONNECTION_TIMEOUT)),
              std::future_status::ready);

    const auto reswipe_result = this->auth_handler->on_token(token_at_evse_3);
    EXPECT_EQ(reswipe_result, TokenHandlingResult::ALREADY_IN_PROCESS);

    this->auth_handler->handle_session_event(
        1, get_session_started_event(types::evse_manager::StartSessionReason::EVConnected));
    waiting_swipe.join();

    EXPECT_EQ(waiting_result, TokenHandlingResult::USED_TO_START_TRANSACTION);
    EXPECT_TRUE(this->auth_receiver->get_authorization(0));
    EXPECT_FALSE(this->auth_receiver->get_authorization(2));
}

/// \brief Test that a master pass token that withdraws a swipe waiting for a plug in does not stop the transaction
/// the waiting token started at an evse the master pass swipe does not reference
TEST_F(AuthTest, test_master_pass_keeps_transaction_at_unreferenced_evse) {
    this->auth_receiver->add_evse_index(2);
    this->auth_handler->init_evse(3, 2, {Connector(1, types::evse_manager::ConnectorTypeEnum::cCCS2)});
    this->auth_handler->set_master_pass_group_id(PARENT_ID_TOKEN);

    const ProvidedIdToken charging_token = get_provided_token(VALID_TOKEN_2, std::vector<int32_t>{3});
    const ProvidedIdToken waiting_token = get_provided_token(VALID_TOKEN_2, std::vector<int32_t>{1, 2});
    const ProvidedIdToken master_pass_token = get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1, 2});

    std::promise<void> waiting_swipe_accepted;
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, charging_token.id_token), TokenValidationStatus::Processing))
        .Times(2);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, charging_token.id_token), TokenValidationStatus::Accepted))
        .WillOnce(Return())
        .WillOnce(Invoke([&waiting_swipe_accepted](const auto&, const auto&) { waiting_swipe_accepted.set_value(); }));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, charging_token.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, charging_token.id_token), TokenValidationStatus::Withdrawn));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, master_pass_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, master_pass_token.id_token), TokenValidationStatus::Withdrawn));
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(_)).Times(0);
    EXPECT_CALL(mock_stop_transaction_callback, Call(_, _)).Times(0);

    this->auth_handler->handle_session_event(
        3, get_session_started_event(types::evse_manager::StartSessionReason::EVConnected));
    const auto charging_result = this->auth_handler->on_token(charging_token);
    ASSERT_TRUE(charging_result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    this->auth_handler->handle_session_event(3, get_transaction_started_event(charging_token));

    TokenHandlingResult waiting_result{};
    std::thread waiting_swipe(
        [this, waiting_token, &waiting_result]() { waiting_result = this->auth_handler->on_token(waiting_token); });
    // the swipe holds the handler lock until it waits for the plug in, so the master pass swipe cannot overtake it
    // once the token is accepted
    EXPECT_EQ(waiting_swipe_accepted.get_future().wait_for(std::chrono::seconds(CONNECTION_TIMEOUT)),
              std::future_status::ready);

    const auto master_pass_result = this->auth_handler->on_token(master_pass_token);
    waiting_swipe.join();

    EXPECT_TRUE(master_pass_result == TokenHandlingResult::WITHDRAWN);
    EXPECT_TRUE(waiting_result == TokenHandlingResult::WITHDRAWN);
    EXPECT_TRUE(this->auth_receiver->get_authorization(2));

    SessionEvent session_finished;
    session_finished.event = SessionEventEnum::SessionFinished;
    this->auth_handler->handle_session_event(3, session_finished);
}

/// \brief Fixture for swipes that withdraw an authorization while another request is handled concurrently. The
/// validation of one token can be held back to keep that token in process for as long as a test needs it.
class AuthConcurrentWithdrawTest : public AuthTest {
protected:
    const std::chrono::seconds WAIT_TIMEOUT{3};

    std::promise<void> validation_entered;
    std::promise<void> validation_released;
    bool handler_blocked{false};

    void TearDown() override {
        AuthTest::TearDown();
        if (this->handler_blocked) {
            // threads are still blocked inside the handler, so it cannot be destroyed
            this->auth_handler.release();
        }
    }

    void allow_any_publish() {
        EXPECT_CALL(mock_publish_token_validation_status_callback, Call(_, _)).Times(::testing::AnyNumber());
    }

    /// Accepts every token like the default validator, but holds back the validation of \p blocked_token until
    /// validation_released is set
    void hold_back_validation_of(const std::string& blocked_token) {
        this->auth_handler->register_validate_token_callback(
            [this, blocked_token](const ProvidedIdToken& provided_token) {
                const auto& id_token = provided_token.id_token.value;
                if (id_token == blocked_token) {
                    this->validation_entered.set_value();
                    this->validation_released.get_future().wait_for(WAIT_TIMEOUT);
                }
                ValidationResult result;
                result.authorization_status = AuthorizationStatus::Accepted;
                if (id_token == VALID_TOKEN_1 || id_token == VALID_TOKEN_3) {
                    result.parent_id_token = {PARENT_ID_TOKEN, types::authorization::IdTokenType::ISO14443};
                }
                return std::vector<ValidationResult>{result};
            });
    }

    bool wait_for_validation_entered() {
        return this->validation_entered.get_future().wait_for(WAIT_TIMEOUT) == std::future_status::ready;
    }

    /// Authorizes evse 1 with \p authorized_token and swipes \p swiped_token, which withdraws that authorization.
    /// A withdraw request for evse 1 arrives while \p swiped_token is still being validated. Returns true if both
    /// the swipe and the withdraw request return.
    bool swipe_and_withdraw_request_return(const std::string& authorized_token, const std::string& swiped_token) {
        const std::vector<int32_t> connectors{1};
        this->allow_any_publish();

        if (this->auth_handler->on_token(get_provided_token(authorized_token, connectors)) !=
            TokenHandlingResult::USED_TO_START_TRANSACTION) {
            ADD_FAILURE() << "evse 1 could not be authorized";
            return false;
        }

        this->hold_back_validation_of(swiped_token);

        auto* handler = this->auth_handler.get();
        auto swipe_returned = std::make_shared<std::promise<void>>();
        auto withdraw_returned = std::make_shared<std::promise<void>>();
        auto swipe_future = swipe_returned->get_future();
        auto withdraw_future = withdraw_returned->get_future();

        std::thread swipe([handler, swipe_returned, token = get_provided_token(swiped_token, connectors)]() {
            handler->on_token(token);
            swipe_returned->set_value();
        });
        EXPECT_TRUE(this->wait_for_validation_entered());

        std::thread withdraw([handler, withdraw_returned]() {
            types::authorization::WithdrawAuthorizationRequest request;
            request.evse_id = 1;
            handler->handle_withdraw_authorization(request);
            withdraw_returned->set_value();
        });
        // let the withdraw request start waiting for the swipe that is still being validated
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        this->validation_released.set_value();

        const auto deadline = std::chrono::steady_clock::now() + WAIT_TIMEOUT;
        const bool returned = swipe_future.wait_until(deadline) == std::future_status::ready &&
                              withdraw_future.wait_until(deadline) == std::future_status::ready;
        if (returned) {
            swipe.join();
            withdraw.join();
        } else {
            swipe.detach();
            withdraw.detach();
            this->handler_blocked = true;
        }
        return returned;
    }

    /// Authorizes evse 1 with VALID_TOKEN_1 and swipes its parent id token. The authorization is reset by a
    /// Deauthorized event after the parent id token swipe decided to withdraw it and before it could do so, because
    /// another withdraw request is still in progress. Returns the result of the parent id token swipe.
    TokenHandlingResult swipe_parent_id_token_while_authorization_is_reset() {
        std::promise<void> parent_swipe_started;
        EXPECT_CALL(mock_publish_token_validation_status_callback, Call(_, _))
            .Times(::testing::AnyNumber())
            .WillRepeatedly(Invoke([&parent_swipe_started](const ProvidedIdToken& token, TokenValidationStatus status) {
                if (token.id_token.value == PARENT_ID_TOKEN && status == TokenValidationStatus::Processing) {
                    parent_swipe_started.set_value();
                }
            }));

        const auto authorized =
            this->auth_handler->on_token(get_provided_token(VALID_TOKEN_1, std::vector<int32_t>{1}));
        EXPECT_TRUE(authorized == TokenHandlingResult::USED_TO_START_TRANSACTION);

        // a withdraw request for a token that is still being validated stays in progress until validation_released
        this->hold_back_validation_of(VALID_TOKEN_2);
        std::thread other_swipe(
            [this]() { this->auth_handler->on_token(get_provided_token(VALID_TOKEN_2, std::vector<int32_t>{2})); });
        EXPECT_TRUE(this->wait_for_validation_entered());
        std::thread other_withdraw([this]() {
            types::authorization::WithdrawAuthorizationRequest request;
            request.id_token = {VALID_TOKEN_2, types::authorization::IdTokenType::ISO14443};
            this->auth_handler->handle_withdraw_authorization(request);
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(200));

        TokenHandlingResult parent_result{};
        std::thread parent_swipe([this, &parent_result]() {
            parent_result = this->auth_handler->on_token(get_provided_token(PARENT_ID_TOKEN, std::vector<int32_t>{1}));
        });
        EXPECT_EQ(parent_swipe_started.get_future().wait_for(WAIT_TIMEOUT), std::future_status::ready);

        // the parent id token swipe holds the handler lock until it waits for the withdraw request in progress, so
        // this event is handled after the swipe found the authorization and before it withdraws it
        SessionEvent deauthorized_event;
        deauthorized_event.event = SessionEventEnum::Deauthorized;
        this->auth_handler->handle_session_event(1, deauthorized_event);

        this->validation_released.set_value();
        other_swipe.join();
        other_withdraw.join();
        parent_swipe.join();
        return parent_result;
    }
};

/// \brief Test that a swipe that withdraws the authorization of a token sharing its parent id and a withdraw request
/// that arrives while this swipe is still being validated do not block each other
TEST_F(AuthConcurrentWithdrawTest, test_deauthorize_on_reswipe_does_not_block_concurrent_withdraw_request) {
    this->auth_handler->set_deauthorize_on_reswipe(true);

    ASSERT_TRUE(this->swipe_and_withdraw_request_return(VALID_TOKEN_1, VALID_TOKEN_3));
}

/// \brief Test that a master pass swipe that withdraws an authorization and a withdraw request that arrives while
/// this swipe is still being validated do not block each other
TEST_F(AuthConcurrentWithdrawTest, test_master_pass_does_not_block_concurrent_withdraw_request) {
    this->auth_handler->set_master_pass_group_id(PARENT_ID_TOKEN);

    ASSERT_TRUE(this->swipe_and_withdraw_request_return(VALID_TOKEN_2, VALID_TOKEN_1));
}

/// \brief Test that a parent id token swipe does not request a stop at an evse whose authorization was reset before
/// the swipe could withdraw it
TEST_F(AuthConcurrentWithdrawTest, test_deauthorize_on_reswipe_does_not_stop_after_authorization_was_reset) {
    this->auth_handler->set_deauthorize_on_reswipe(true);
    this->auth_handler->set_stop_transaction_on_reswipe(true);
    EXPECT_CALL(mock_stop_transaction_callback, Call(_, _)).Times(0);

    const auto result = this->swipe_parent_id_token_while_authorization_is_reset();

    ASSERT_FALSE(result == TokenHandlingResult::USED_TO_STOP_TRANSACTION);
}

/// \brief Test that a parent id token swipe does not reauthorize an evse whose authorization was reset before the
/// swipe could withdraw it
TEST_F(AuthConcurrentWithdrawTest, test_deauthorize_on_reswipe_does_not_reauthorize_after_authorization_was_reset) {
    this->auth_handler->set_deauthorize_on_reswipe(true);
    this->auth_handler->set_stop_transaction_on_reswipe(false);
    EXPECT_CALL(mock_stop_transaction_callback, Call(_, _)).Times(0);

    const auto result = this->swipe_parent_id_token_while_authorization_is_reset();

    ASSERT_FALSE(result == TokenHandlingResult::USED_TO_REAUTHORIZE);
}

/// \brief Test TimedOut is published when authorization was provided but transaction has never been started.
TEST_F(AuthTest, test_token_timed_out) {
    // In order to time-out waiting for a plug-in event, we need to get select_connector to wait for a plug-in event
    // in the first place.
    // To get select_connector to wait for a plug-in event, we must provide more then one connector here, since if we
    // provide only 1, select_connector would just return the single connector.
    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::TimedOut));

    TokenHandlingResult result;
    std::thread t1([this, provided_token, &result]() { result = this->auth_handler->on_token(provided_token); });
    t1.join();

    ASSERT_TRUE(result == TokenHandlingResult::TIMEOUT);

    // wait for timeout, after which TimedOut should be published.
    std::this_thread::sleep_for(std::chrono::seconds(CONNECTION_TIMEOUT + 1));
}

/// \brief Test that in case of a plug in timeout, no authorization is given to the EVSE afterwards
TEST_F(AuthTest, test_plug_in_time_out) {
    const SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(1, session_event);

    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);

    // ensure that the timeout has elapsed
    const auto delay = std::chrono::milliseconds(250) + std::chrono::seconds(CONNECTION_TIMEOUT);
    std::this_thread::sleep_for(delay);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Rejected));

    // no connector should be available since the plug-in event has timed out
    TokenHandlingResult result;
    std::thread t1([this, provided_token, &result]() { result = this->auth_handler->on_token(provided_token); });
    t1.join();

    ASSERT_TRUE(result == TokenHandlingResult::NO_CONNECTOR_AVAILABLE);

    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test that authorization is given to the EVSE afterwards if plug-in timeout is disabled
TEST_F(AuthTest, test_plug_in_time_out_disabled) {
    this->auth_handler->set_plug_in_timeout_enabled(false);
    const SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(1, session_event);

    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);

    std::this_thread::sleep_for(std::chrono::seconds(CONNECTION_TIMEOUT));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart));

    TokenHandlingResult result;
    std::thread t1([this, provided_token, &result]() { result = this->auth_handler->on_token(provided_token); });
    t1.join();

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);

    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test if a valid id_token is rejected in case a previous token is already assigned to the EVSE
TEST_F(AuthTest, test_subsequent_valid_tokens) {
    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken provided_token_2 = get_provided_token(VALID_TOKEN_2, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Rejected));

    TokenHandlingResult result1;
    TokenHandlingResult result2;

    std::thread t1([this, provided_token_1, &result1]() { result1 = this->auth_handler->on_token(provided_token_1); });
    t1.join();
    std::thread t2([this, provided_token_2, &result2]() { result2 = this->auth_handler->on_token(provided_token_2); });
    t2.join();

    ASSERT_TRUE(result1 == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(result2 == TokenHandlingResult::NO_CONNECTOR_AVAILABLE);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test if a authorization can be withdrawn if an EV was connected and authorization was granted before
TEST_F(AuthTest, test_withdraw_authorization) {
    const SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(1, session_event);

    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Withdrawn));
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(0)).Times(1);
    EXPECT_CALL(mock_stop_transaction_callback, Call(_, _)).Times(0);

    const auto result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));

    types::authorization::WithdrawAuthorizationRequest withdraw_request;
    withdraw_request.evse_id = 1;

    auto withdraw_result = this->auth_handler->handle_withdraw_authorization(withdraw_request);

    ASSERT_EQ(withdraw_result, WithdrawAuthorizationResult::Accepted);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));

    SessionEvent deauthorized_event;
    deauthorized_event.event = SessionEventEnum::Deauthorized;
    this->auth_handler->handle_session_event(1, deauthorized_event);

    withdraw_result = this->auth_handler->handle_withdraw_authorization(withdraw_request);
    ASSERT_EQ(withdraw_result, WithdrawAuthorizationResult::AuthorizationNotFound);
}

/// \brief Test that a handled withdraw request does not withdraw tokens presented afterwards
TEST_F(AuthTest, test_withdraw_authorization_does_not_affect_later_tokens) {
    const SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(1, session_event);

    types::authorization::WithdrawAuthorizationRequest withdraw_request;
    withdraw_request.evse_id = 1;
    ASSERT_EQ(this->auth_handler->handle_withdraw_authorization(withdraw_request),
              WithdrawAuthorizationResult::AuthorizationNotFound);

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_2, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart));

    const auto result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test if a authorization can be withdrawn while authorization process is still selecting an EVSE
TEST_F(AuthTest, test_withdraw_authorization_while_waiting_for_ev_plugin) {

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token1 = get_provided_token(VALID_TOKEN_1, connectors);
    ProvidedIdToken provided_token2 = get_provided_token(VALID_TOKEN_2, connectors);

    std::mutex mtx;
    std::condition_variable cv;
    bool processing_called1 = false;
    bool processing_called2 = false;

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token1.id_token), TokenValidationStatus::Processing))
        .WillOnce(Invoke([&]() {
            std::unique_lock<std::mutex> lock(mtx);
            processing_called1 = true;
            cv.notify_all(); // Notify that the processing call happened
        }));
    ;
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token1.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token1.id_token), TokenValidationStatus::Withdrawn));
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(0)).Times(0);
    EXPECT_CALL(mock_stop_transaction_callback, Call(_, _)).Times(0);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token2.id_token), TokenValidationStatus::Processing))
        .WillOnce(Invoke([&]() {
            std::unique_lock<std::mutex> lock(mtx);
            processing_called2 = true;
            cv.notify_all(); // Notify that the processing call happened
        }));
    ;
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token2.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token2.id_token), TokenValidationStatus::Withdrawn));
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(0)).Times(0);
    EXPECT_CALL(mock_stop_transaction_callback, Call(_, _)).Times(0);

    TokenHandlingResult result1;
    TokenHandlingResult result2;

    std::thread t1([this, provided_token1, &result1]() { result1 = this->auth_handler->on_token(provided_token1); });
    std::thread t2([this, provided_token2, &result2]() { result2 = this->auth_handler->on_token(provided_token2); });

    WithdrawAuthorizationResult withdraw_authorization_result1;
    types::authorization::WithdrawAuthorizationRequest withdraw_request1;
    withdraw_request1.id_token = {VALID_TOKEN_1, types::authorization::IdTokenType::ISO14443};

    WithdrawAuthorizationResult withdraw_authorization_result2;
    types::authorization::WithdrawAuthorizationRequest withdraw_request2;
    withdraw_request2.id_token = {VALID_TOKEN_2, types::authorization::IdTokenType::ISO14443};

    // Wait for TokenValidationStatus::Processing to be triggered
    {
        std::unique_lock<std::mutex> lock(mtx);
        cv.wait(lock, [&]() { return processing_called1 and processing_called2; });
    }

    std::thread t3([this, withdraw_request1, &withdraw_authorization_result1]() {
        withdraw_authorization_result1 = this->auth_handler->handle_withdraw_authorization(withdraw_request1);
    });
    std::thread t4([this, withdraw_request2, &withdraw_authorization_result2]() {
        withdraw_authorization_result2 = this->auth_handler->handle_withdraw_authorization(withdraw_request2);
    });

    t1.join();
    t2.join();
    t3.join();
    t4.join();

    ASSERT_EQ(result1, TokenHandlingResult::WITHDRAWN);
    ASSERT_EQ(withdraw_authorization_result1, WithdrawAuthorizationResult::Accepted);
    ASSERT_EQ(result2, TokenHandlingResult::WITHDRAWN);
    ASSERT_EQ(withdraw_authorization_result2, WithdrawAuthorizationResult::Accepted);

    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test if a authorization is not withdrawn if the token does not match and the authorization requests ends with
/// a timeout
TEST_F(AuthTest, test_withdraw_authorization_while_waiting_for_ev_plugin_timeout) {

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);

    std::mutex mtx;
    std::condition_variable cv;
    bool processing_called = false;

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing))
        .WillOnce(Invoke([&]() {
            std::unique_lock<std::mutex> lock(mtx);
            processing_called = true;
            cv.notify_all(); // Notify that the processing call happened
        }));
    ;
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::TimedOut));
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(_)).Times(0);
    EXPECT_CALL(mock_stop_transaction_callback, Call(_, _)).Times(0);

    TokenHandlingResult result;
    std::thread t1([this, provided_token, &result]() { result = this->auth_handler->on_token(provided_token); });

    WithdrawAuthorizationResult withdraw_authorization_result;
    types::authorization::WithdrawAuthorizationRequest withdraw_request;
    withdraw_request.id_token = {VALID_TOKEN_2, types::authorization::IdTokenType::ISO14443};

    // Wait for TokenValidationStatus::Processing to be triggered
    {
        std::unique_lock<std::mutex> lock(mtx);
        cv.wait(lock, [&]() { return processing_called; });
    }

    std::thread t2([this, withdraw_request, &withdraw_authorization_result]() {
        withdraw_authorization_result = this->auth_handler->handle_withdraw_authorization(withdraw_request);
    });

    t1.join();
    t2.join();

    ASSERT_EQ(result, TokenHandlingResult::TIMEOUT);
    ASSERT_EQ(withdraw_authorization_result, WithdrawAuthorizationResult::AuthorizationNotFound);

    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test if a authorization can be withdrawn during an active transaction
TEST_F(AuthTest, test_withdraw_authorization_during_transaction) {
    const SessionEvent session_started_event =
        get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(1, session_started_event);

    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(_)).Times(0);
    EXPECT_CALL(mock_stop_transaction_callback, Call(0, _)).Times(1);

    const auto result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));

    const SessionEvent transaction_started_event = get_transaction_started_event(provided_token);
    this->auth_handler->handle_session_event(1, transaction_started_event);

    types::authorization::WithdrawAuthorizationRequest withdraw_request;
    withdraw_request.id_token = {VALID_TOKEN_1, types::authorization::IdTokenType::ISO14443};
    this->auth_handler->handle_withdraw_authorization(withdraw_request);
}

/// \brief Test two successive authorization requests and connector selection. The first authorization request targets
/// only connector1, the second authorization request targets connector1 and connector2. Connector2 should be selected,
/// since the transaction at connector1 is already running.
TEST_F(AuthTest, test_two_authorization_plug_events) {

    std::vector<int32_t> connector_1{1};
    std::vector<int32_t> all_connectors{1, 2};

    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connector_1);
    ProvidedIdToken provided_token_2 = get_provided_token(VALID_TOKEN_2, all_connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::UsedToStart));
    TokenHandlingResult result1;

    std::thread t1([this, provided_token_1, &result1]() { result1 = this->auth_handler->on_token(provided_token_1); });

    SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);

    std::thread t2([this, session_event]() { this->auth_handler->handle_session_event(1, session_event); });

    t1.join();
    t2.join();

    ASSERT_TRUE(result1 == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));

    SessionEvent session_event2 = get_transaction_started_event(provided_token_1);
    this->auth_handler->handle_session_event(1, session_event2);

    TokenHandlingResult result2;
    std::thread t3([this, provided_token_2, &result2]() { result2 = this->auth_handler->on_token(provided_token_2); });

    t3.join();

    ASSERT_TRUE(result2 == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_TRUE(this->auth_receiver->get_authorization(1));
}

TEST_F(AuthTest, test_token_swipe_race_with_timeout) {

    auto token_entered_promise = std::make_shared<std::promise<void>>();
    auto timeout_entered_promise = std::make_shared<std::promise<void>>();

    std::shared_future<void> token_entered_future = token_entered_promise->get_future();
    std::shared_future<void> timeout_entered_future = timeout_entered_promise->get_future();

    std::atomic<bool> token_validation_started{false};
    std::atomic<bool> timeout_triggered{false};

    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);

    // Plug-in first
    SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(1, session_event);

    this->auth_handler->register_validate_token_callback(
        [token_entered_promise, timeout_entered_future](const ProvidedIdToken& provided_token) {
            token_entered_promise->set_value();
            timeout_entered_future.wait();

            ValidationResult result;
            result.authorization_status = AuthorizationStatus::Accepted;
            result.parent_id_token = {PARENT_ID_TOKEN, types::authorization::IdTokenType::ISO14443};
            return std::vector<ValidationResult>{ValidationResult{}, result};
        });

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Rejected));

    TokenHandlingResult result;

    std::thread token_thread([&]() {
        std::this_thread::sleep_for(std::chrono::milliseconds((CONNECTION_TIMEOUT * 1000) - 200));
        result = this->auth_handler->on_token(provided_token);
    });

    std::thread timeout_simulation_thread([timeout_entered_promise, token_entered_future, &timeout_triggered]() {
        token_entered_future.wait();
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        timeout_triggered = true;
        timeout_entered_promise->set_value();
    });

    token_thread.join();
    timeout_simulation_thread.join();

    ASSERT_TRUE(timeout_triggered);
    ASSERT_EQ(result, TokenHandlingResult::NO_CONNECTOR_AVAILABLE);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
}

/// \brief Test case-insensitive token comparison for authorization
TEST_F(AuthTest, test_case_insensitive_authorization) {
    const SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(1, session_event);

    std::vector<int32_t> connectors{1};
    // Lowercase token for provided token
    ProvidedIdToken provided_token = get_provided_token("valid_rfid_1", connectors);

    // Validation callback returns uppercase VALID_TOKEN_1
    ProvidedIdToken expected = provided_token;
    expected.parent_id_token = {PARENT_ID_TOKEN, types::authorization::IdTokenType::ISO14443};

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback, Call(expected, TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback, Call(expected, TokenValidationStatus::UsedToStart));

    const auto result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Test case-insensitive token comparison for stopping transactions
TEST_F(AuthTest, test_case_insensitive_stop_transaction) {
    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);
    // Create a token with different case for stopping the transaction
    ProvidedIdToken stop_token = get_provided_token("VALID_rfid_1", connectors);

    SessionEvent session_event1 = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    SessionEvent session_event2 = get_transaction_started_event(provided_token);

    this->auth_handler->handle_session_event(1, session_event1);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing))
        .Times(1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted))
        .Times(1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart))
        .Times(1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, stop_token.id_token), TokenValidationStatus::Processing))
        .Times(1);
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, stop_token.id_token), TokenValidationStatus::UsedToStop))
        .Times(1);

    auto result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));

    this->auth_handler->handle_session_event(1, session_event2);

    result = this->auth_handler->on_token(stop_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_STOP_TRANSACTION);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
}

/// \brief Test case-insensitive parent ID token comparison for stopping transactions
TEST_F(AuthTest, test_case_insensitive_parent_id_stop_transaction) {
    TokenHandlingResult result;

    std::vector<int32_t> connectors{1, 2};
    ProvidedIdToken provided_token_1 = get_provided_token(VALID_TOKEN_1, connectors);
    // Use different case for parent ID token
    ProvidedIdToken provided_token_2 = get_provided_token(VALID_TOKEN_3, connectors);

    SessionEvent session_event1 = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(1, session_event1);

    SessionEvent session_event2 = get_transaction_started_event(provided_token_1);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::Processing));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::Accepted));

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_1.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token_2.id_token), TokenValidationStatus::UsedToStop));
    // Start transaction with VALID_TOKEN_1
    result = this->auth_handler->on_token(provided_token_1);
    this->auth_handler->handle_session_event(1, session_event2);

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));

    // Stop transaction with VALID_TOKEN_3 (has same parent ID as VALID_TOKEN_1)
    result = this->auth_handler->on_token(provided_token_2);

    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_STOP_TRANSACTION);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
}

/// \brief Test case-insensitive comparison with master pass group ID
TEST_F(AuthTest, test_case_insensitive_master_pass_group_id) {
    // Set master group id with different case than what will be returned in validation
    this->auth_handler->set_master_pass_group_id("parent_rfid"); // lowercase
    this->auth_handler->set_prioritize_authorization_over_stopping_transaction(false);

    const SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(1, session_event);

    // Test with a token that would have master group ID as parent - should be rejected initially
    auto provided_token = get_provided_token("PARENT_RFID"); // uppercase

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Rejected));

    auto result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::REJECTED);

    // Start a transaction with a valid token
    provided_token = get_provided_token(VALID_TOKEN_2);
    provided_token.parent_id_token = std::nullopt;

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart));
    result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);

    SessionEvent session_event2 = get_transaction_started_event(provided_token);
    this->auth_handler->handle_session_event(1, session_event2);

    // Test if master group id token can stop transactions (case insensitive)
    // Use a token that gets validated and returns a parent_id_token matching master group ID (different case)
    provided_token.id_token = {VALID_TOKEN_1, types::authorization::IdTokenType::ISO14443};

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStop));

    result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_STOP_TRANSACTION);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
}

/// \brief Test case-insensitive withdraw authorization
TEST_F(AuthTest, test_case_insensitive_withdraw_authorization) {
    const SessionEvent session_event = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(1, session_event);

    std::vector<int32_t> connectors{1};
    ProvidedIdToken provided_token = get_provided_token(VALID_TOKEN_1, connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Withdrawn));
    EXPECT_CALL(mock_withdraw_authorization_callback_mock, Call(0)).Times(1);

    const auto result = this->auth_handler->on_token(provided_token);
    ASSERT_TRUE(result == TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));

    // Test withdraw with different case
    types::authorization::WithdrawAuthorizationRequest withdraw_request;
    withdraw_request.evse_id = 1;
    withdraw_request.id_token = {"valid_RFID_1", types::authorization::IdTokenType::ISO14443};

    auto withdraw_result = this->auth_handler->handle_withdraw_authorization(withdraw_request);

    ASSERT_EQ(withdraw_result, WithdrawAuthorizationResult::Accepted);
    ASSERT_FALSE(this->auth_receiver->get_authorization(0));
}

/// \brief Test case-insensitive reservation matching
TEST_F(AuthTest, test_case_insensitive_reservation_matching) {
    TokenHandlingResult result;

    Reservation reservation;
    reservation.evse_id = 1;
    reservation.id_token = "VALID_rfid_2"; // Different case
    reservation.reservation_id = 1;
    reservation.connector_type = types::evse_manager::ConnectorTypeEnum::cCCS2;
    reservation.expiry_time = Everest::Date::to_rfc3339(date::utc_clock::now() + std::chrono::hours(1));

    const auto reservation_result = this->auth_handler->handle_reservation(reservation);
    ASSERT_EQ(reservation_result, ReservationResult::Accepted);

    SessionEvent session_event_1;
    session_event_1.event = SessionEventEnum::ReservationStart;
    this->auth_handler->handle_session_event(1, session_event_1);

    SessionEvent session_event_2 = get_session_started_event(types::evse_manager::StartSessionReason::EVConnected);
    this->auth_handler->handle_session_event(1, session_event_2);

    std::vector<int32_t> connectors{1, 2};
    // Use different case for token comparison
    ProvidedIdToken provided_token = get_provided_token("valid_RFID_2", connectors);

    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Processing));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::Accepted));
    EXPECT_CALL(mock_publish_token_validation_status_callback,
                Call(Field(&ProvidedIdToken::id_token, provided_token.id_token), TokenValidationStatus::UsedToStart));
    result = this->auth_handler->on_token(provided_token);

    ASSERT_EQ(result, TokenHandlingResult::USED_TO_START_TRANSACTION);
    ASSERT_TRUE(this->auth_receiver->get_authorization(0));
    ASSERT_FALSE(this->auth_receiver->get_authorization(1));
}

/// \brief Reservations restored from the store at startup (B11.FR.05)
class AuthRestoredReservationTest : public ::testing::Test {
protected:
    static constexpr int32_t RESERVATION_ID = 7;

    kvsIntf kvs;
    std::unique_ptr<AuthHandler> auth_handler;
    StrictMock<MockFunction<bool(const std::optional<int>& evse_id, const int& reservation_id,
                                 const std::optional<Reservation>& reservation)>>
        mock_reserved_callback;
    StrictMock<MockFunction<void(const std::optional<int32_t>& evse_id, const int32_t reservation_id,
                                 const ReservationEndReason reason, const bool send_reservation_update)>>
        mock_reservation_cancelled_callback;

    void SetUp() override {
        Reservation reservation;
        reservation.evse_id = 1;
        reservation.id_token = VALID_TOKEN_1;
        reservation.reservation_id = RESERVATION_ID;
        reservation.connector_type = types::evse_manager::ConnectorTypeEnum::cCCS2;
        reservation.expiry_time = Everest::Date::to_rfc3339(date::utc_clock::now() + std::chrono::hours(1));
        this->kvs.call_store("reservation_auth_handler_test_id",
                             Array{json::object({{"evse_id", 1}, {"reservation", reservation}})});

        this->auth_handler =
            std::make_unique<AuthHandler>(SelectionAlgorithm::PlugEvents, CONNECTION_TIMEOUT, true, false, false, true,
                                          false, "auth_handler_test_id", &this->kvs);
        this->auth_handler->register_reserved_callback(this->mock_reserved_callback.AsStdFunction());
        this->auth_handler->register_reservation_cancelled_callback(
            [](const std::optional<int32_t>, const int32_t, const ReservationEndReason, const bool) {});
        this->auth_handler->init_evse(1, 0, {Connector(1, types::evse_manager::ConnectorTypeEnum::cCCS2)});
        this->auth_handler->init_evse(2, 1, {Connector(1, types::evse_manager::ConnectorTypeEnum::cCCS2)});
    }

    void submit(const int evse_id, const SessionEventEnum event_type) {
        SessionEvent event;
        event.event = event_type;
        this->auth_handler->handle_session_event(evse_id, event);
    }

    void watch_reservation_cancelled() {
        this->auth_handler->register_reservation_cancelled_callback(
            this->mock_reservation_cancelled_callback.AsStdFunction());
    }
};

TEST_F(AuthRestoredReservationTest, applied_once_on_enabled) {
    // No Enabled reported yet, so nothing is applied at load.
    this->auth_handler->initialize();

    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(1), RESERVATION_ID, _)).WillOnce(Return(true));
    this->submit(1, SessionEventEnum::Enabled);
    this->submit(1, SessionEventEnum::Enabled);
    this->submit(2, SessionEventEnum::Enabled);
}

TEST_F(AuthRestoredReservationTest, applied_with_reservation_details) {
    this->auth_handler->initialize();

    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(1), RESERVATION_ID,
                                                   Optional(AllOf(Field(&Reservation::reservation_id, RESERVATION_ID),
                                                                  Field(&Reservation::id_token, VALID_TOKEN_1)))))
        .WillOnce(Return(true));
    this->submit(1, SessionEventEnum::Enabled);
}

TEST_F(AuthRestoredReservationTest, applied_at_load_when_already_enabled) {
    this->submit(1, SessionEventEnum::Enabled);

    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(1), RESERVATION_ID, _)).WillOnce(Return(true));
    this->auth_handler->initialize();
    this->submit(1, SessionEventEnum::Enabled);
}

TEST_F(AuthRestoredReservationTest, refused_by_evse_manager_is_cancelled) {
    this->auth_handler->initialize();

    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(1), RESERVATION_ID, _)).WillOnce(Return(false));
    this->submit(1, SessionEventEnum::Enabled);

    EXPECT_FALSE(this->auth_handler->handle_cancel_reservation(RESERVATION_ID).first);
}

TEST_F(AuthRestoredReservationTest, refused_by_evse_manager_is_announced) {
    this->watch_reservation_cancelled();
    this->auth_handler->initialize();

    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(1), RESERVATION_ID, _)).WillOnce(Return(false));
    EXPECT_CALL(this->mock_reservation_cancelled_callback,
                Call(std::optional<int32_t>(1), RESERVATION_ID, ReservationEndReason::Cancelled, true));
    this->submit(1, SessionEventEnum::Enabled);
}

TEST_F(AuthRestoredReservationTest, refused_after_cancel_is_not_announced_again) {
    this->watch_reservation_cancelled();
    this->auth_handler->initialize();

    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(1), RESERVATION_ID, _))
        .WillOnce(
            Invoke([this](const std::optional<int>&, const int& reservation_id, const std::optional<Reservation>&) {
                // Cancelled by the CSMS while the EvseManager is being called, as reservationImpl does.
                const auto cancelled = this->auth_handler->handle_cancel_reservation(reservation_id);
                this->auth_handler->call_reservation_cancelled(reservation_id, ReservationEndReason::Cancelled,
                                                               cancelled.second, false);
                return false;
            }));
    EXPECT_CALL(this->mock_reservation_cancelled_callback,
                Call(std::optional<int32_t>(1), RESERVATION_ID, ReservationEndReason::Cancelled, false));
    this->submit(1, SessionEventEnum::Enabled);
}

TEST_F(AuthRestoredReservationTest, cancelled_while_applying_is_cancelled_at_evse_manager) {
    this->watch_reservation_cancelled();
    this->auth_handler->initialize();

    EXPECT_CALL(this->mock_reserved_callback, Call(std::optional<int>(1), RESERVATION_ID, _))
        .WillOnce(
            Invoke([this](const std::optional<int>&, const int& reservation_id, const std::optional<Reservation>&) {
                this->auth_handler->handle_cancel_reservation(reservation_id);
                return true;
            }));
    EXPECT_CALL(this->mock_reservation_cancelled_callback,
                Call(std::optional<int32_t>(1), RESERVATION_ID, ReservationEndReason::Cancelled, false));
    this->submit(1, SessionEventEnum::Enabled);
}

} // namespace module
