// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

// cmds:
//   validate_remote_start:

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <thread>

#include <generic_ocpp.hpp>

#include "stubs/generic_ocpp_stub.hpp"

namespace {
using namespace stubs;
using namespace std::chrono_literals;
using RemoteStartRequest = ocpp_multi::GenericChargePointCallbacks::RemoteStartRequest;

class RemoteStartValidatorTester : public GenericOcppRequiresTester {
protected:
    std::vector<json> received;

    void SetUp() override {
        GenericOcppRequiresTester::SetUp();
        interfaces->subscribe_var("ocpp_remote_start_validator", "call_validate_remote_start",
                                  [this](const auto&, const auto&, const auto& data) { received.push_back(data); });
    }

    static RemoteStartRequest make_request() {
        RemoteStartRequest request;
        request.token.idToken = "TOKEN123";
        request.token.type = "ISO14443";
        return request;
    }
};

TEST_F(RemoteStartValidatorTester, disabledAcceptsWithoutCalling) {
    interfaces->add_remote_start_validator("validator");
    config.RemoteStartValidationTimeoutMs = 0;

    const auto verdict = ocpp->cb_validate_remote_start(make_request());

    EXPECT_TRUE(verdict.accepted);
    EXPECT_FALSE(verdict.status_info.has_value());
    EXPECT_TRUE(received.empty());
}

TEST_F(RemoteStartValidatorTester, notConnectedRejects) {
    config.RemoteStartValidationTimeoutMs = 1000;

    const auto verdict = ocpp->cb_validate_remote_start(make_request());

    EXPECT_FALSE(verdict.accepted);
    ASSERT_TRUE(verdict.status_info.has_value());
    EXPECT_EQ(verdict.status_info->reasonCode.get(), "NoValidator");
}

TEST_F(RemoteStartValidatorTester, acceptedByValidator) {
    interfaces->add_remote_start_validator("validator");
    config.RemoteStartValidationTimeoutMs = 1000;
    interfaces->add_cmd_result(R"({"status":"Accepted"})"_json);

    auto request = make_request();
    request.group_id_token = ocpp::v2::IdToken{};
    request.group_id_token->idToken = "PARENT456";
    request.group_id_token->type = "ISO14443";
    request.evse_id = 2;
    request.remote_start_id = 42;
    request.has_charging_profile = true;
    const auto verdict = ocpp->cb_validate_remote_start(request);

    EXPECT_TRUE(verdict.accepted);
    ASSERT_EQ(received.size(), 1);
    const auto& sent = received[0].at("request");
    EXPECT_FALSE(sent.at("request_id").get<std::string>().empty());
    EXPECT_EQ(sent.at("timeout_ms"), 1000);
    EXPECT_EQ(sent.at("id_token").at("value"), "TOKEN123");
    EXPECT_EQ(sent.at("group_id_token").at("value"), "PARENT456");
    EXPECT_EQ(sent.at("evse_ids"), json::array({2}));
    EXPECT_EQ(sent.at("remote_start_id"), 42);
    EXPECT_EQ(sent.at("has_charging_profile"), true);
}

TEST_F(RemoteStartValidatorTester, requestWithoutEvseHasEmptyEvseIds) {
    interfaces->add_remote_start_validator("validator");
    config.RemoteStartValidationTimeoutMs = 1000;
    interfaces->add_cmd_result(R"({"status":"Accepted"})"_json);

    ocpp->cb_validate_remote_start(make_request());

    ASSERT_EQ(received.size(), 1);
    const auto& sent = received[0].at("request");
    EXPECT_EQ(sent.at("evse_ids"), json::array());
    EXPECT_FALSE(sent.contains("remote_start_id"));
    EXPECT_FALSE(sent.contains("group_id_token"));
    EXPECT_EQ(sent.at("has_charging_profile"), false);
}

TEST_F(RemoteStartValidatorTester, eachRequestHasItsOwnId) {
    interfaces->add_remote_start_validator("validator");
    config.RemoteStartValidationTimeoutMs = 1000;
    interfaces->add_cmd_result(R"({"status":"Accepted"})"_json);
    interfaces->add_cmd_result(R"({"status":"Accepted"})"_json);

    ocpp->cb_validate_remote_start(make_request());
    ocpp->cb_validate_remote_start(make_request());

    ASSERT_EQ(received.size(), 2);
    EXPECT_NE(received[0].at("request").at("request_id"), received[1].at("request").at("request_id"));
}

TEST_F(RemoteStartValidatorTester, rejectedByValidatorPassesReason) {
    interfaces->add_remote_start_validator("validator");
    config.RemoteStartValidationTimeoutMs = 1000;
    interfaces->add_cmd_result(
        R"({"status":"Rejected","status_info":{"reason_code":"SiteBusy","additional_info":"try later"}})"_json);

    const auto verdict = ocpp->cb_validate_remote_start(make_request());

    EXPECT_FALSE(verdict.accepted);
    ASSERT_TRUE(verdict.status_info.has_value());
    EXPECT_EQ(verdict.status_info->reasonCode.get(), "SiteBusy");
    ASSERT_TRUE(verdict.status_info->additionalInfo.has_value());
    EXPECT_EQ(verdict.status_info->additionalInfo->get(), "try later");
}

TEST_F(RemoteStartValidatorTester, failingValidatorRejects) {
    interfaces->add_remote_start_validator("validator");
    config.RemoteStartValidationTimeoutMs = 1000;
    interfaces->set_remote_start_validator_behaviour(0ms, true);

    const auto verdict = ocpp->cb_validate_remote_start(make_request());

    EXPECT_FALSE(verdict.accepted);
    ASSERT_TRUE(verdict.status_info.has_value());
    EXPECT_EQ(verdict.status_info->reasonCode.get(), "ValidationFailed");
}

TEST_F(RemoteStartValidatorTester, slowValidatorRejectsAndBlocksRequestsUntilItReturns) {
    interfaces->add_remote_start_validator("validator");
    config.RemoteStartValidationTimeoutMs = 1;
    // longer than the timeout plus the grace time
    interfaces->set_remote_start_validator_behaviour(1500ms);
    interfaces->add_cmd_result(R"({"status":"Accepted"})"_json);
    interfaces->add_cmd_result(R"({"status":"Accepted"})"_json);

    const auto start = std::chrono::steady_clock::now();
    auto verdict = ocpp->cb_validate_remote_start(make_request());
    const auto waited = std::chrono::steady_clock::now() - start;

    EXPECT_FALSE(verdict.accepted);
    ASSERT_TRUE(verdict.status_info.has_value());
    EXPECT_EQ(verdict.status_info->reasonCode.get(), "ValidationTimeout");
    EXPECT_GE(waited, 500ms);
    EXPECT_LT(waited, 1400ms);

    // the first call is still running
    verdict = ocpp->cb_validate_remote_start(make_request());
    EXPECT_FALSE(verdict.accepted);
    ASSERT_TRUE(verdict.status_info.has_value());
    EXPECT_EQ(verdict.status_info->reasonCode.get(), "ValidatorBusy");
    EXPECT_EQ(received.size(), 1);

    // once it has returned, requests are validated again
    interfaces->set_remote_start_validator_behaviour(0ms);
    std::this_thread::sleep_for(1500ms);
    verdict = ocpp->cb_validate_remote_start(make_request());
    EXPECT_TRUE(verdict.accepted);
    EXPECT_EQ(received.size(), 2);
}

} // namespace
