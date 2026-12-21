// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gtest/gtest.h>

#include <ocpp/v2/utils.hpp>

namespace ocpp::v2 {

namespace {
json transaction_event_call(const std::string& trigger_reason) {
    return json::array({2,
                        "message-id",
                        "TransactionEvent",
                        {{"eventType", "Updated"},
                         {"triggerReason", trigger_reason},
                         {"seqNo", 3},
                         {"transactionInfo", {{"transactionId", "tx"}, {"chargingState", "Charging"}}}}});
}
} // namespace

TEST(AdaptCallToOcppVersionTest, TxResumedIsReplacedForOcpp201) {
    EXPECT_EQ(utils::adapt_call_to_ocpp_version(transaction_event_call("TxResumed"), OcppProtocolVersion::v201),
              transaction_event_call("ChargingStateChanged"));
}

TEST(AdaptCallToOcppVersionTest, TxResumedIsKeptUnlessConnectedWithOcpp201) {
    const auto call = transaction_event_call("TxResumed");
    EXPECT_EQ(utils::adapt_call_to_ocpp_version(call, OcppProtocolVersion::v21), call);
    EXPECT_EQ(utils::adapt_call_to_ocpp_version(call, OcppProtocolVersion::Unknown), call);
}

TEST(AdaptCallToOcppVersionTest, OtherMessagesAreUnchangedForOcpp201) {
    const auto other_reason = transaction_event_call("CablePluggedIn");
    EXPECT_EQ(utils::adapt_call_to_ocpp_version(other_reason, OcppProtocolVersion::v201), other_reason);

    const auto other_action = json::array({2, "message-id", "Heartbeat", {{"triggerReason", "TxResumed"}}});
    EXPECT_EQ(utils::adapt_call_to_ocpp_version(other_action, OcppProtocolVersion::v201), other_action);

    const auto call_result = json::array({3, "message-id", {{"triggerReason", "TxResumed"}}});
    EXPECT_EQ(utils::adapt_call_to_ocpp_version(call_result, OcppProtocolVersion::v201), call_result);

    const auto call_error = json::array({4, "message-id", "TransactionEvent", "TxResumed", json::object()});
    EXPECT_EQ(utils::adapt_call_to_ocpp_version(call_error, OcppProtocolVersion::v201), call_error);
}

} // namespace ocpp::v2
