// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <future>
#include <memory>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/core/null_deleter.hpp>
#include <boost/log/core.hpp>
#include <boost/log/expressions.hpp>
#include <boost/log/sinks/sync_frontend.hpp>
#include <boost/log/sinks/text_ostream_backend.hpp>
#include <boost/make_shared.hpp>

#include <ocpp/common/websocket/websocket_base.hpp>
#include <ocpp/common/websocket/websocket_libwebsockets.hpp>

#include "evse_security_mock.hpp"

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

WebsocketConnectionOptions make_options(const std::optional<std::string>& authorization_key, int security_profile = 1) {
    WebsocketConnectionOptions options{};
    const auto* uri = security_profile == 1 ? "ws://localhost:9000" : "wss://localhost:9000";
    options.csms_uri = Uri::parse_and_validate(uri, "cp001", security_profile);
    options.security_profile = security_profile;
    options.authorization_key = authorization_key;
    return options;
}

class ShortKeyWarnings {
public:
    ShortKeyWarnings() {
        auto backend = boost::make_shared<boost::log::sinks::text_ostream_backend>();
        backend->add_stream(boost::shared_ptr<std::ostream>(&m_log, boost::null_deleter()));
        m_sink = boost::make_shared<Sink>(backend);
        m_sink->set_formatter(boost::log::expressions::stream << boost::log::expressions::smessage);
        boost::log::core::get()->add_sink(m_sink);
    }
    ~ShortKeyWarnings() {
        boost::log::core::get()->remove_sink(m_sink);
    }
    ShortKeyWarnings(const ShortKeyWarnings&) = delete;
    ShortKeyWarnings& operator=(const ShortKeyWarnings&) = delete;
    ShortKeyWarnings(ShortKeyWarnings&&) = delete;
    ShortKeyWarnings& operator=(ShortKeyWarnings&&) = delete;

    std::size_t count() const {
        m_sink->flush();
        const auto log = m_log.str();
        std::size_t count = 0;
        for (auto pos = log.find(warning); pos != std::string::npos; pos = log.find(warning, pos + 1)) {
            ++count;
        }
        return count;
    }

private:
    using Sink = boost::log::sinks::synchronous_sink<boost::log::sinks::text_ostream_backend>;
    static constexpr const char* warning = "AuthorizationKey with only";
    std::ostringstream m_log;
    boost::shared_ptr<Sink> m_sink;
};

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

TEST(WebsocketAuthorizationKeyWarning, ShortKeyWarnsOnceAcrossReconnects) {
    const ShortKeyWarnings warnings;
    AuthorizationHeaderWebsocket websocket(make_options("short"));
    websocket.set_connection_options(make_options("short"));
    websocket.set_connection_options(make_options("short"));
    EXPECT_EQ(warnings.count(), 1);
}

TEST(WebsocketAuthorizationKeyWarning, ChangedKeyWarnsOnceIncludingTheFollowingReconnect) {
    AuthorizationHeaderWebsocket websocket(make_options("DummyAuthorizationKey123"));
    const ShortKeyWarnings warnings;
    websocket.set_authorization_key("short");
    websocket.set_connection_options(make_options("short"));
    EXPECT_EQ(warnings.count(), 1);
}

TEST(WebsocketAuthorizationKeyWarning, NoWarningForLongKey) {
    const ShortKeyWarnings warnings;
    AuthorizationHeaderWebsocket websocket(make_options("DummyAuthorizationKey123"));
    EXPECT_EQ(warnings.count(), 0);
}

TEST(WebsocketAuthorizationKeyWarning, NoWarningWithoutBasicAuthentication) {
    const ShortKeyWarnings warnings;
    AuthorizationHeaderWebsocket websocket(make_options("short", 3));
    websocket.set_authorization_key("other");
    EXPECT_EQ(warnings.count(), 0);
}

TEST(WebsocketAuthorizationKeyWarning, WarnsWhenSecurityProfileStartsUsingTheKey) {
    const ShortKeyWarnings warnings;
    AuthorizationHeaderWebsocket websocket(make_options("short", 3));
    websocket.set_connection_options(make_options("short", 2));
    EXPECT_EQ(warnings.count(), 1);
}

// The listener completes the TCP connection, so that the client gets to assembling the handshake request.
TEST(WebsocketAuthorizationHeader, HandshakeWithoutAuthorizationKeyFailsTheConnectionAttempt) {
    using boost::asio::ip::tcp;
    boost::asio::io_context io_context;
    const tcp::acceptor acceptor(io_context, tcp::endpoint(boost::asio::ip::address_v4::loopback(), 0));

    auto options = make_options(std::nullopt);
    options.csms_uri = Uri::parse_and_validate("ws://127.0.0.1:" + std::to_string(acceptor.local_endpoint().port()),
                                               "cp001", options.security_profile);
    options.ocpp_versions = {OcppProtocolVersion::v201};
    options.max_connection_attempts = 1;

    std::promise<void> stopped_connecting;
    WebsocketLibwebsockets websocket(options, std::make_shared<testing::NiceMock<EvseSecurityMock>>());
    websocket.register_connected_callback([](OcppProtocolVersion) {});
    websocket.register_disconnected_callback([]() {});
    websocket.register_message_callback([](const std::string&) {});
    websocket.register_stopped_connecting_callback(
        [&stopped_connecting](WebsocketCloseReason) { stopped_connecting.set_value(); });

    ASSERT_TRUE(websocket.start_connecting());
    EXPECT_EQ(stopped_connecting.get_future().wait_for(std::chrono::seconds(10)), std::future_status::ready);
    EXPECT_FALSE(websocket.is_connected());
    websocket.disconnect(WebsocketCloseReason::Normal);
}

} // namespace ocpp
