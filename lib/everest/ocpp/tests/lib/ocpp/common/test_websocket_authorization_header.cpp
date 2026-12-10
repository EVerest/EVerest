// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gtest/gtest.h>

#include <optional>
#include <string>

#include <ocpp/common/websocket/websocket_base.hpp>

namespace ocpp {
namespace {

class AuthorizationHeaderWebsocket : public WebsocketBase {
public:
    explicit AuthorizationHeaderWebsocket(const WebsocketConnectionOptions& options) {
        set_connection_options_base(options);
    }

    using WebsocketBase::getAuthorizationHeader;

    bool start_connecting() override {
        return false;
    }
    void set_connection_options(const WebsocketConnectionOptions& options) override {
        set_connection_options_base(options);
    }
    void reconnect(long /*delay*/) override {
    }
    void close(const WebsocketCloseReason /*code*/, const std::string& /*reason*/) override {
    }
    bool send(const std::string& /*message*/) override {
        return false;
    }
    void ping() override {
    }
};

WebsocketConnectionOptions make_options(const std::optional<std::string>& authorization_key) {
    WebsocketConnectionOptions options{};
    options.csms_uri = Uri::parse_and_validate("ws://localhost:9000", "cp001", 1);
    options.security_profile = 1;
    options.authorization_key = authorization_key;
    return options;
}

} // namespace

TEST(WebsocketAuthorizationHeader, AbsentWithoutAuthorizationKey) {
    AuthorizationHeaderWebsocket websocket(make_options(std::nullopt));
    EXPECT_EQ(websocket.getAuthorizationHeader(), std::nullopt);
}

TEST(WebsocketAuthorizationHeader, EncodesChargePointIdAndKey) {
    AuthorizationHeaderWebsocket websocket(make_options("DummyAuthorizationKey123"));
    EXPECT_EQ(websocket.getAuthorizationHeader(), "Basic Y3AwMDE6RHVtbXlBdXRob3JpemF0aW9uS2V5MTIz");
}

TEST(WebsocketAuthorizationHeader, LongCredentialsStayOnOneLine) {
    // encodes to more than 64 characters, where PEM style base64 would break the line
    AuthorizationHeaderWebsocket websocket(make_options("0123456789abcdefABCDEF0123456789abcdef!\"#$%&/()=?"));
    EXPECT_EQ(websocket.getAuthorizationHeader(),
              "Basic Y3AwMDE6MDEyMzQ1Njc4OWFiY2RlZkFCQ0RFRjAxMjM0NTY3ODlhYmNkZWYhIiMkJSYvKCk9Pw==");
}

} // namespace ocpp
