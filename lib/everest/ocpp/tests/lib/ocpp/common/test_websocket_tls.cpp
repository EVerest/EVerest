// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

// Connects the websocket client to a minimal TLS websocket server, to check what depends on the libwebsockets
// integration: that security policies are checked before the HTTP request, and that TLS sessions are resumed.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <sys/socket.h>
#include <unistd.h>

#include <ocpp/common/websocket/websocket_libwebsockets.hpp>

#include "evse_security_mock.hpp"
#include "tls_test_utils.hpp"

using namespace std::chrono_literals;

namespace ocpp {
namespace {

using tls::testing::Chain;
using tls::testing::Ptr;
using tls::testing::Role;

struct ServerConnection {
    bool handshake_done{false};
    bool session_reused{false};
    std::string request;
};

/// \brief Accepts \p connections one after the other, upgrades each to a websocket and closes it
class WebsocketServer {
public:
    WebsocketServer(Ptr<SSL_CTX> ctx, int connections) :
        ctx(std::move(ctx)), listener(socket(AF_INET, SOCK_STREAM, 0)) {
        const std::string id = "test";
        SSL_CTX_set_session_id_context(this->ctx.get(), reinterpret_cast<const unsigned char*>(id.data()),
                                       static_cast<unsigned int>(id.size()));
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t length = sizeof(address);
        bind(this->listener, reinterpret_cast<sockaddr*>(&address), length);
        listen(this->listener, 5);
        getsockname(this->listener, reinterpret_cast<sockaddr*>(&address), &length);
        this->port = ntohs(address.sin_port);
        this->result = std::async(std::launch::async, [this, connections]() {
            std::vector<ServerConnection> results;
            for (int i = 0; i < connections; i++) {
                results.push_back(this->serve());
            }
            return results;
        });
    }

    ~WebsocketServer() {
        shutdown(this->listener, SHUT_RDWR);
        close(this->listener);
    }

    std::vector<ServerConnection> wait() {
        if (this->result.wait_for(20s) != std::future_status::ready) {
            ADD_FAILURE() << "the client did not connect often enough";
            shutdown(this->listener, SHUT_RDWR);
        }
        return this->result.get();
    }

    std::uint16_t port{};

private:
    ServerConnection serve() {
        ServerConnection connection;
        const int fd = accept(this->listener, nullptr, nullptr);
        if (fd < 0) {
            return connection;
        }
        const timeval timeout{5, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

        const Ptr<SSL> ssl(SSL_new(this->ctx.get()));
        SSL_set_fd(ssl.get(), fd);
        if (SSL_accept(ssl.get()) == 1) {
            connection.handshake_done = true;
            connection.session_reused = SSL_session_reused(ssl.get()) == 1;

            std::array<char, 4096> buffer{};
            const int received = SSL_read(ssl.get(), buffer.data(), static_cast<int>(buffer.size()));
            if (received > 0) {
                connection.request.assign(buffer.data(), static_cast<std::size_t>(received));
                const auto response = make_response(connection.request);
                SSL_write(ssl.get(), response.data(), static_cast<int>(response.size()));
                std::this_thread::sleep_for(200ms);
            }
            SSL_shutdown(ssl.get());
        }
        close(fd);
        return connection;
    }

    static std::string make_response(const std::string& request) {
        const std::string header = "Sec-WebSocket-Key: ";
        const auto begin = request.find(header) + header.size();
        const auto accept =
            request.substr(begin, request.find("\r\n", begin) - begin) + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

        std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
        unsigned int digest_length = 0;
        EVP_Digest(accept.data(), accept.size(), digest.data(), &digest_length, EVP_sha1(), nullptr);
        std::array<unsigned char, 64> encoded{};
        const auto encoded_length = EVP_EncodeBlock(encoded.data(), digest.data(), static_cast<int>(digest_length));

        return "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
               "Sec-WebSocket-Protocol: ocpp2.0.1\r\nSec-WebSocket-Accept: " +
               std::string(reinterpret_cast<const char*>(encoded.data()), static_cast<std::size_t>(encoded_length)) +
               "\r\n\r\n";
    }

    Ptr<SSL_CTX> ctx;
    int listener;
    std::future<std::vector<ServerConnection>> result;
};

class WebsocketTls : public ::testing::Test {
protected:
    std::filesystem::path root_file;
    std::shared_ptr<::testing::NiceMock<EvseSecurityMock>> evse_security{
        std::make_shared<::testing::NiceMock<EvseSecurityMock>>()};
    std::unique_ptr<WebsocketLibwebsockets> websocket;
    std::promise<void> connected;
    std::promise<void> stopped;
    std::mutex mutex;
    std::vector<ConnectionFailedReason> failures;

    void TearDown() override {
        if (this->websocket != nullptr) {
            // Joins the threads, which the destructor does not do once the connection attempts are exhausted
            this->websocket->close(WebsocketCloseReason::Normal, "end of test");
        }
        this->websocket.reset();
        std::filesystem::remove(this->root_file);
    }

    void trust(const Chain& csms) {
        static int count = 0;
        this->root_file = std::filesystem::temp_directory_path() /
                          ("websocket_tls_" + std::to_string(getpid()) + "_" + std::to_string(count++) + ".pem");
        const std::unique_ptr<BIO, decltype(&BIO_free)> bio(BIO_new(BIO_s_mem()), &BIO_free);
        PEM_write_bio_X509(bio.get(), csms.root().x509.get());
        char* data = nullptr;
        const auto size = BIO_get_mem_data(bio.get(), &data);
        std::ofstream(this->root_file) << std::string(data, static_cast<std::size_t>(size));

        ON_CALL(*this->evse_security, is_ca_certificate_installed(::testing::_)).WillByDefault(::testing::Return(true));
        ON_CALL(*this->evse_security, get_verify_location(::testing::_))
            .WillByDefault(::testing::Return(this->root_file.string()));
    }

    void connect(std::uint16_t port, SecurityPolicy policy, int attempts) {
        WebsocketConnectionOptions options;
        options.csms_uri = Uri::parse_and_validate("wss://localhost:" + std::to_string(port), "cp001", 2);
        options.security_profile = 2;
        options.ocpp_versions = {OcppProtocolVersion::v201};
        options.authorization_key = "DummyAuthorizationKey123";
        options.message_timeout = 5s;
        options.max_connection_attempts = attempts;
        options.supported_ciphers_12 = "ECDHE-ECDSA-AES256-GCM-SHA384";
        options.supported_ciphers_13 = "TLS_AES_256_GCM_SHA384";
        options.verify_csms_common_name = true;
        options.security_policy = policy;

        this->websocket = std::make_unique<WebsocketLibwebsockets>(options, this->evse_security);
        this->websocket->register_connected_callback([this, first = true](OcppProtocolVersion) mutable {
            if (std::exchange(first, false)) {
                this->connected.set_value();
            }
        });
        this->websocket->register_disconnected_callback([]() {});
        this->websocket->register_stopped_connecting_callback([this, first = true](WebsocketCloseReason) mutable {
            if (std::exchange(first, false)) {
                this->stopped.set_value();
            }
        });
        this->websocket->register_message_callback([](const std::string&) {});
        this->websocket->register_connection_failed_callback([this](ConnectionFailedReason reason) {
            const std::lock_guard lock(this->mutex);
            this->failures.push_back(reason);
        });
        ASSERT_TRUE(this->websocket->start_connecting());
    }

    std::vector<ConnectionFailedReason> wait_for_failure() {
        EXPECT_EQ(this->stopped.get_future().wait_for(20s), std::future_status::ready);
        const std::lock_guard lock(this->mutex);
        return this->failures;
    }
};

class WebsocketTlsResumption : public WebsocketTls, public ::testing::WithParamInterface<int> {};

INSTANTIATE_TEST_SUITE_P(Versions, WebsocketTlsResumption, ::testing::Values(TLS1_2_VERSION, TLS1_3_VERSION),
                         [](const auto& info) { return info.param == TLS1_2_VERSION ? "Tls12" : "Tls13"; });

TEST_P(WebsocketTlsResumption, ReconnectResumesTheSession) {
    const Chain csms("localhost", Role::Server, {"P-384", "P-384"});
    trust(csms);
    auto ctx = make_server_ctx(csms);
    SSL_CTX_set_max_proto_version(ctx.get(), GetParam());
    WebsocketServer server(std::move(ctx), 2);

    connect(server.port, SecurityPolicy::Tls12_2025, 5);
    EXPECT_EQ(this->connected.get_future().wait_for(10s), std::future_status::ready);

    const auto connections = server.wait();
    ASSERT_EQ(connections.size(), 2);
    EXPECT_FALSE(connections[0].session_reused);
    EXPECT_TRUE(connections[1].session_reused);
    EXPECT_FALSE(connections[1].request.empty());
}

TEST_F(WebsocketTls, PasswordIsNotSentToACsmsThatViolatesThePolicy) {
    const Chain csms("localhost", Role::WithoutExtendedKeyUsage, {"P-384", "P-384"});
    trust(csms);
    WebsocketServer server(make_server_ctx(csms), 1);

    connect(server.port, SecurityPolicy::Tls12_2025, 1);
    const auto connections = server.wait();
    EXPECT_TRUE(connections[0].handshake_done);
    EXPECT_TRUE(connections[0].request.empty());
    EXPECT_EQ(wait_for_failure(), std::vector{ConnectionFailedReason::InvalidCSMSCertificate});
}

TEST_F(WebsocketTls, UnsupportedTlsVersionIsReported) {
    const Chain csms("localhost", Role::Server, {"P-384", "P-384"});
    trust(csms);
    auto ctx = make_server_ctx(csms);
    SSL_CTX_set_max_proto_version(ctx.get(), TLS1_2_VERSION);
    WebsocketServer server(std::move(ctx), 1);

    connect(server.port, SecurityPolicy::Tls13_2025, 1);
    EXPECT_FALSE(server.wait()[0].handshake_done);
    EXPECT_EQ(wait_for_failure(), std::vector{ConnectionFailedReason::InvalidTLSVersion});
}

} // namespace
} // namespace ocpp
