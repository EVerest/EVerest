// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

// cmds:
//   remote_start_verdict:
// vars:
//   remote_start_validation_request:
//   remote_start_result:

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <functional>
#include <future>
#include <thread>

#include <generic_ocpp.hpp>

#include "stubs/generic_ocpp_stub.hpp"

namespace {
using namespace stubs;
using namespace std::chrono_literals;
using RemoteStartRequest = ocpp_multi::GenericChargePointCallbacks::RemoteStartRequest;

class RemoteStartValidationTester : public GenericOcppProvidesTester {
protected:
    std::vector<json> requests;
    std::vector<json> results;
    // called with the request_id of every published request, on the thread that validates the remote start
    std::function<void(const std::string&)> on_request;

    void SetUp() override {
        GenericOcppProvidesTester::SetUp();
        interfaces->subscribe_var("ocpp_generic", "remote_start_validation_request",
                                  [this](const auto&, const auto&, const auto& data) {
                                      requests.push_back(data);
                                      if (on_request) {
                                          on_request(data.at("request_id").template get<std::string>());
                                      }
                                  });
        interfaces->subscribe_var("ocpp_generic", "remote_start_result",
                                  [this](const auto&, const auto&, const auto& data) { results.push_back(data); });
    }

    static RemoteStartRequest make_request() {
        RemoteStartRequest request;
        request.token.idToken = "TOKEN123";
        request.token.type = "ISO14443";
        return request;
    }

    static types::ocpp::RemoteStartValidationResponse make_verdict(const std::string& request_id,
                                                                   types::ocpp::RemoteStartValidationStatus status) {
        types::ocpp::RemoteStartValidationResponse verdict;
        verdict.request_id = request_id;
        verdict.status = status;
        return verdict;
    }

    void answer_with(types::ocpp::RemoteStartValidationStatus status) {
        on_request = [this, status](const std::string& request_id) {
            EXPECT_TRUE(ocpp->handle_remote_start_verdict(make_verdict(request_id, status)));
        };
    }
};

TEST_F(RemoteStartValidationTester, disabledAcceptsWithoutPublishing) {

    const auto verdict = ocpp->cb_validate_remote_start(make_request());

    EXPECT_TRUE(verdict.accepted);
    EXPECT_FALSE(verdict.status_info.has_value());
    EXPECT_TRUE(requests.empty());
}

TEST_F(RemoteStartValidationTester, acceptedByVerdict) {
    config.RemoteStartValidationEnabled = true;
    config.RemoteStartValidationTimeoutMs = 300;
    answer_with(types::ocpp::RemoteStartValidationStatus::Accepted);

    auto request = make_request();
    request.group_id_token = ocpp::v2::IdToken{};
    request.group_id_token->idToken = "PARENT456";
    request.group_id_token->type = "ISO14443";
    request.evse_id = 2;
    request.remote_start_id = 42;
    const auto verdict = ocpp->cb_validate_remote_start(request);

    EXPECT_TRUE(verdict.accepted);
    ASSERT_EQ(requests.size(), 1);
    const auto& sent = requests[0];
    EXPECT_FALSE(sent.at("request_id").get<std::string>().empty());
    EXPECT_EQ(sent.at("id_token").at("value"), "TOKEN123");
    EXPECT_EQ(sent.at("group_id_token").at("value"), "PARENT456");
    EXPECT_EQ(sent.at("evse_id"), 2);
    EXPECT_EQ(sent.at("remote_start_id"), 42);
}

TEST_F(RemoteStartValidationTester, requestWithoutEvseHasNoEvseId) {
    config.RemoteStartValidationEnabled = true;
    config.RemoteStartValidationTimeoutMs = 300;
    answer_with(types::ocpp::RemoteStartValidationStatus::Accepted);

    ocpp->cb_validate_remote_start(make_request());

    ASSERT_EQ(requests.size(), 1);
    EXPECT_FALSE(requests[0].contains("evse_id"));
    EXPECT_FALSE(requests[0].contains("remote_start_id"));
    EXPECT_FALSE(requests[0].contains("group_id_token"));
}

TEST_F(RemoteStartValidationTester, eachRequestHasItsOwnId) {
    config.RemoteStartValidationEnabled = true;
    config.RemoteStartValidationTimeoutMs = 300;
    answer_with(types::ocpp::RemoteStartValidationStatus::Accepted);

    ocpp->cb_validate_remote_start(make_request());
    ocpp->cb_validate_remote_start(make_request());

    ASSERT_EQ(requests.size(), 2);
    EXPECT_NE(requests[0].at("request_id"), requests[1].at("request_id"));
}

TEST_F(RemoteStartValidationTester, rejectedByVerdictPassesReason) {
    config.RemoteStartValidationEnabled = true;
    config.RemoteStartValidationTimeoutMs = 300;
    on_request = [this](const std::string& request_id) {
        auto verdict = make_verdict(request_id, types::ocpp::RemoteStartValidationStatus::Rejected);
        verdict.status_info = types::ocpp::StatusInfoType{"SiteBusy", "try later"};
        EXPECT_TRUE(ocpp->handle_remote_start_verdict(verdict));
    };

    const auto verdict = ocpp->cb_validate_remote_start(make_request());

    EXPECT_FALSE(verdict.accepted);
    ASSERT_TRUE(verdict.status_info.has_value());
    EXPECT_EQ(verdict.status_info->reasonCode.get(), "SiteBusy");
    ASSERT_TRUE(verdict.status_info->additionalInfo.has_value());
    EXPECT_EQ(verdict.status_info->additionalInfo->get(), "try later");
}

TEST_F(RemoteStartValidationTester, verdictFromAnotherThreadEndsTheWait) {
    config.RemoteStartValidationEnabled = true;
    config.RemoteStartValidationTimeoutMs = 500;
    std::future<bool> used;
    on_request = [this, &used](const std::string& request_id) {
        used = std::async(std::launch::async, [this, request_id]() {
            std::this_thread::sleep_for(50ms);
            return ocpp->handle_remote_start_verdict(
                make_verdict(request_id, types::ocpp::RemoteStartValidationStatus::Accepted));
        });
    };

    const auto start = std::chrono::steady_clock::now();
    const auto verdict = ocpp->cb_validate_remote_start(make_request());
    const auto waited = std::chrono::steady_clock::now() - start;

    EXPECT_TRUE(verdict.accepted);
    EXPECT_TRUE(used.get());
    EXPECT_LT(waited, 400ms);
}

TEST_F(RemoteStartValidationTester, noVerdictRejectsAfterTheTimeout) {
    config.RemoteStartValidationEnabled = true;
    config.RemoteStartValidationTimeoutMs = 100;

    const auto start = std::chrono::steady_clock::now();
    const auto verdict = ocpp->cb_validate_remote_start(make_request());
    const auto waited = std::chrono::steady_clock::now() - start;

    EXPECT_FALSE(verdict.accepted);
    ASSERT_TRUE(verdict.status_info.has_value());
    EXPECT_EQ(verdict.status_info->reasonCode.get(), "ValidationTimeout");
    EXPECT_GE(waited, 100ms);
    EXPECT_LT(waited, 1000ms);

    // a verdict that comes too late is not used
    const auto request_id = requests.at(0).at("request_id").get<std::string>();
    EXPECT_FALSE(ocpp->handle_remote_start_verdict(
        make_verdict(request_id, types::ocpp::RemoteStartValidationStatus::Accepted)));
}

TEST_F(RemoteStartValidationTester, verdictForAnotherRequestIsIgnored) {
    config.RemoteStartValidationEnabled = true;
    config.RemoteStartValidationTimeoutMs = 100;
    on_request = [this](const std::string&) {
        EXPECT_FALSE(ocpp->handle_remote_start_verdict(
            make_verdict("another-request", types::ocpp::RemoteStartValidationStatus::Accepted)));
    };

    const auto verdict = ocpp->cb_validate_remote_start(make_request());

    EXPECT_FALSE(verdict.accepted);
    ASSERT_TRUE(verdict.status_info.has_value());
    EXPECT_EQ(verdict.status_info->reasonCode.get(), "ValidationTimeout");
}

TEST_F(RemoteStartValidationTester, secondVerdictIsIgnored) {
    config.RemoteStartValidationEnabled = true;
    config.RemoteStartValidationTimeoutMs = 300;
    on_request = [this](const std::string& request_id) {
        EXPECT_TRUE(ocpp->handle_remote_start_verdict(
            make_verdict(request_id, types::ocpp::RemoteStartValidationStatus::Rejected)));
        EXPECT_FALSE(ocpp->handle_remote_start_verdict(
            make_verdict(request_id, types::ocpp::RemoteStartValidationStatus::Accepted)));
    };

    EXPECT_FALSE(ocpp->cb_validate_remote_start(make_request()).accepted);
}

TEST_F(RemoteStartValidationTester, verdictWithoutARequestIsIgnored) {
    EXPECT_FALSE(ocpp->handle_remote_start_verdict(
        make_verdict("no-request", types::ocpp::RemoteStartValidationStatus::Accepted)));
}

TEST_F(RemoteStartValidationTester, resultIsPublishedForAValidatedRequest) {
    config.RemoteStartValidationEnabled = true;
    config.RemoteStartValidationTimeoutMs = 300;
    answer_with(types::ocpp::RemoteStartValidationStatus::Accepted);

    ocpp->cb_validate_remote_start(make_request());
    ocpp->cb_remote_start_response(true, std::nullopt);
    // a response without a validated request before it is not reported
    ocpp->cb_remote_start_response(true, std::nullopt);

    ASSERT_EQ(results.size(), 1);
    EXPECT_EQ(results[0].at("request_id"), requests.at(0).at("request_id"));
    EXPECT_EQ(results[0].at("status"), "Accepted");
    EXPECT_FALSE(results[0].contains("status_info"));
}

TEST_F(RemoteStartValidationTester, rejectedResultCarriesTheReason) {
    config.RemoteStartValidationEnabled = true;
    config.RemoteStartValidationTimeoutMs = 300;
    answer_with(types::ocpp::RemoteStartValidationStatus::Accepted);

    ocpp->cb_validate_remote_start(make_request());
    ocpp::v2::StatusInfo status_info;
    status_info.reasonCode = "InternalError";
    status_info.additionalInfo = "profile not stored";
    ocpp->cb_remote_start_response(false, status_info);

    ASSERT_EQ(results.size(), 1);
    EXPECT_EQ(results[0].at("request_id"), requests.at(0).at("request_id"));
    EXPECT_EQ(results[0].at("status"), "Rejected");
    EXPECT_EQ(results[0].at("status_info").at("reason_code"), "InternalError");
    EXPECT_EQ(results[0].at("status_info").at("additional_info"), "profile not stored");
}

TEST_F(RemoteStartValidationTester, timeoutIsReportedAsResult) {
    config.RemoteStartValidationEnabled = true;
    config.RemoteStartValidationTimeoutMs = 100;

    const auto verdict = ocpp->cb_validate_remote_start(make_request());
    ocpp->cb_remote_start_response(false, verdict.status_info);

    ASSERT_EQ(results.size(), 1);
    EXPECT_EQ(results[0].at("status"), "Rejected");
    EXPECT_EQ(results[0].at("status_info").at("reason_code"), "ValidationTimeout");
}

TEST_F(RemoteStartValidationTester, noResultWhenDisabled) {
    ocpp->cb_validate_remote_start(make_request());
    ocpp->cb_remote_start_response(true, std::nullopt);

    EXPECT_TRUE(results.empty());
}

} // namespace
