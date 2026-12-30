// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "ocpp/common/websocket/websocket_uri.hpp"

using namespace ocpp;

TEST(WebsocketUriTest, EmptyStrings) {
    EXPECT_THROW(Uri::parse_and_validate("", "cp0001", 1), std::invalid_argument);
    EXPECT_THROW(Uri::parse_and_validate("ws://test.uri.com", "", 1), std::invalid_argument);
}

TEST(WebsocketUriTest, UriInvalid) {
    EXPECT_THROW(Uri::parse_and_validate("://invalid", "cp0001", 1), std::invalid_argument);
    EXPECT_THROW(Uri::parse_and_validate("ws:test.uri.com", "cp0001", 1), std::invalid_argument);
}

TEST(WebsocketUriTest, InvalidSecurityLevel) {
    EXPECT_THROW(Uri::parse_and_validate("wss://test.uri.com", "cp0001", 4), std::invalid_argument);
}

TEST(WebsocketUriTest, SecurityLevelMismatch) {
    EXPECT_THROW(Uri::parse_and_validate("wss://test.uri.com", "cp0001", 1), std::invalid_argument);
    EXPECT_THROW(Uri::parse_and_validate("ws://test.uri.com", "cp0001", 2), std::invalid_argument);
    EXPECT_THROW(Uri::parse_and_validate("ws://test.uri.com", "cp0001", 3), std::invalid_argument);
}

TEST(WebsocketUriTest, AppendingIdentity) {
    EXPECT_EQ(Uri::parse_and_validate("ws://test.uri.com/path", "cp0001", 1).string(), "ws://test.uri.com/path/cp0001");
    EXPECT_EQ(Uri::parse_and_validate("ws://test.uri.com/path/", "cp0001", 1).string(),
              "ws://test.uri.com/path/cp0001");
    EXPECT_EQ(Uri::parse_and_validate("ws://test.uri.com/path/cp0001", "cp0001", 1).string(),
              "ws://test.uri.com/path/cp0001");
}

TEST(WebsocketUriTest, RequestPathPercentEncodesChargepointId) {
    EXPECT_EQ(Uri::parse_and_validate("ws://test.uri.com/path", "cp0001", 1).get_request_path(), "/path/cp0001");
    EXPECT_EQ(Uri::parse_and_validate("ws://test.uri.com", "cp0001", 1).get_request_path(), "/cp0001");

    // Of these characters, only '|' is not allowed in a path segment (RFC 3986 section 3.3)
    auto uri = Uri::parse_and_validate("ws://test.uri.com/path/", "OT-TEST*_=+|@.:003", 1);
    EXPECT_EQ(uri.get_request_path(), "/path/OT-TEST*_=+%7C@.:003");
    EXPECT_EQ(uri.get_chargepoint_id(), "OT-TEST*_=+|@.:003");

    EXPECT_EQ(Uri::parse_and_validate("ws://test.uri.com/", "cp 1%/?#", 1).get_request_path(), "/cp%201%25%2F%3F%23");
}

TEST(WebsocketUriTest, SetsCorrectPortForUri) {
    auto uri_temp1 = Uri(Uri::parse_and_validate("test.uri.com/path/", "cp0001", 1));
    EXPECT_EQ(uri_temp1.string(), "ws://test.uri.com/path/cp0001");
    EXPECT_EQ(uri_temp1.get_port(), uri_default_port);

    auto uri_temp2 = Uri(Uri::parse_and_validate("test.uri.com/path/", "cp0001", 2));
    EXPECT_EQ(uri_temp2.string(), "wss://test.uri.com/path/cp0001");
    EXPECT_EQ(uri_temp2.get_port(), uri_default_secure_port);
}

TEST(WebsocketUriTest, SecurityLevelZeroAllowsSecureAndUnsecure) {
    auto unsecure = Uri::parse_and_validate("ws://test.uri.com/path", "cp0001", 0);
    EXPECT_FALSE(unsecure.get_secure());
    EXPECT_EQ(unsecure.string(), "ws://test.uri.com/path/cp0001");

    auto secure = Uri::parse_and_validate("wss://test.uri.com/path", "cp0001", 0);
    EXPECT_TRUE(secure.get_secure());
    EXPECT_EQ(secure.string(), "wss://test.uri.com/path/cp0001");
}

TEST(WebsocketUriTest, GetSecureMatchesScheme) {
    EXPECT_FALSE(Uri::parse_and_validate("ws://test.uri.com", "cp0001", 1).get_secure());
    EXPECT_TRUE(Uri::parse_and_validate("wss://test.uri.com", "cp0001", 2).get_secure());
}
