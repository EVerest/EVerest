// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "charge_point_test_base.hpp"

namespace ocpp::v16 {

namespace {
constexpr std::int32_t CONNECTOR = 1;
constexpr auto SESSION_ID = "unlock-connector-session";
constexpr auto ID_TAG = "DEADBEEF";
constexpr auto STOP_TRANSACTION_ACTION = "StopTransaction";
} // namespace

class ChargePointUnlockConnectorTest : public ChargePointTestBase {
protected:
    struct Unlock {
        std::int32_t connector;
        UnlockConnectorTrigger trigger;
        std::size_t stop_transactions_sent;
    };
    std::vector<Unlock> unlocks;
    std::unique_ptr<ChargePointImpl> charge_point;

    nlohmann::json response_payload_for_locked(const std::string& action) override {
        if (action == "StartTransaction") {
            return nlohmann::json{{"idTagInfo", {{"status", "Accepted"}}}, {"transactionId", 42}};
        }
        return ChargePointTestBase::response_payload_for_locked(action);
    }

    void start_charge_point(UnlockStatus status) {
        this->charge_point = make_charge_point();
        this->charge_point->register_unlock_connector_callback(
            [this, status](std::int32_t connector, UnlockConnectorTrigger trigger) {
                this->unlocks.push_back({connector, trigger, count_action(STOP_TRANSACTION_ACTION)});
                return status;
            });
        this->charge_point->start({{0, ChargePointStatus::Available}, {CONNECTOR, ChargePointStatus::Available}},
                                  BootReasonEnum::PowerUp, {});
        this->charge_point->on_websocket_connected(0, ocpp::v2::NetworkConnectionProfile{},
                                                   ocpp::OcppProtocolVersion::v16);
        ASSERT_TRUE(wait_for_action_count("StatusNotification", 1, WAIT_TIMEOUT));
        ASSERT_TRUE(wait_for_all_answered());
    }

    void run_transaction(Reason stop_reason) {
        this->charge_point->on_session_started(CONNECTOR, SESSION_ID, ocpp::SessionStartedReason::EVConnected,
                                               std::nullopt);
        this->charge_point->on_transaction_started(CONNECTOR, SESSION_ID, ID_TAG, 0.0, std::nullopt, ocpp::DateTime(),
                                                   std::nullopt);
        ASSERT_TRUE(wait_for_action_count("StartTransaction", 1, WAIT_TIMEOUT));
        ASSERT_TRUE(wait_for_all_answered());
        this->charge_point->on_transaction_stopped(CONNECTOR, SESSION_ID, stop_reason, ocpp::DateTime(), 1000.0F,
                                                   std::nullopt, std::nullopt, std::nullopt);
        ASSERT_TRUE(wait_for_action_count(STOP_TRANSACTION_ACTION, 1, WAIT_TIMEOUT));
    }

    void stop_charge_point() {
        EXPECT_TRUE(wait_for_all_answered());
        this->charge_point->stop();
    }
};

TEST_F(ChargePointUnlockConnectorTest, RequestIsAnsweredWithTheStatusOfTheCallback) {
    ASSERT_NO_FATAL_FAILURE(start_charge_point(UnlockStatus::UnlockFailed));

    this->to_charge_point(nlohmann::json{2, "unlock", "UnlockConnector", {{"connectorId", CONNECTOR}}}.dump());

    const auto answer = wait_for_answer("unlock");
    ASSERT_TRUE(answer.has_value());
    EXPECT_EQ(answer->at(0), 3);
    EXPECT_EQ(answer->at(2).at("status"), "UnlockFailed");
    ASSERT_EQ(this->unlocks.size(), 1);
    EXPECT_EQ(this->unlocks.front().connector, CONNECTOR);
    EXPECT_EQ(this->unlocks.front().trigger, UnlockConnectorTrigger::UnlockConnectorRequest);

    stop_charge_point();
}

TEST_F(ChargePointUnlockConnectorTest, EvDisconnectUnlocksBeforeTheTransactionIsStopped) {
    this->configuration->setUnlockConnectorOnEVSideDisconnect(true);
    ASSERT_NO_FATAL_FAILURE(start_charge_point(UnlockStatus::Unlocked));

    ASSERT_NO_FATAL_FAILURE(run_transaction(Reason::EVDisconnected));

    ASSERT_EQ(this->unlocks.size(), 1);
    EXPECT_EQ(this->unlocks.front().connector, CONNECTOR);
    EXPECT_EQ(this->unlocks.front().trigger, UnlockConnectorTrigger::EVDisconnected);
    EXPECT_EQ(this->unlocks.front().stop_transactions_sent, 0);

    stop_charge_point();
}

TEST_F(ChargePointUnlockConnectorTest, OtherStopReasonsDoNotUnlock) {
    this->configuration->setUnlockConnectorOnEVSideDisconnect(true);
    ASSERT_NO_FATAL_FAILURE(start_charge_point(UnlockStatus::Unlocked));

    ASSERT_NO_FATAL_FAILURE(run_transaction(Reason::Local));

    EXPECT_TRUE(this->unlocks.empty());

    stop_charge_point();
}

} // namespace ocpp::v16
