// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <gtest/gtest.h>

#include <ocpp/common/websocket/tls_curves.hpp>

#include "tls_test_utils.hpp"

namespace ocpp::tls {

using namespace testing;

class TlsCurves : public ::testing::TestWithParam<int> {
protected:
    static WeakCurves connect(SSL_CTX& client, SSL_CTX& server) {
        SSL_CTX_set_min_proto_version(&server, GetParam());
        SSL_CTX_set_max_proto_version(&server, GetParam());
        Connection connection(client, server);
        EXPECT_TRUE(connection.handshake());
        return find_weak_curves(*connection.client);
    }
};

INSTANTIATE_TEST_SUITE_P(Versions, TlsCurves, ::testing::Values(TLS1_2_VERSION, TLS1_3_VERSION),
                         [](const auto& info) { return info.param == TLS1_2_VERSION ? "Tls12" : "Tls13"; });

TEST_P(TlsCurves, P384IsPreferredWhenTheServerSupportsBoth) {
    const Chain csms("csms", Role::Server, {"P-384", "P-384", "P-384"});
    const auto client = make_client_ctx(csms);
    const auto server = make_server_ctx(csms);
    ASSERT_TRUE(prefer_p384(*client));
    SSL_CTX_set1_groups_list(server.get(), "P-256:X25519:P-384");

    EXPECT_TRUE(connect(*client, *server).empty());
}

TEST_P(TlsCurves, P256ServerIsStillAccepted) {
    const Chain csms("csms", Role::Server, {"P-256", "P-256", "P-256"});
    const auto client = make_client_ctx(csms);
    const auto server = make_server_ctx(csms);
    ASSERT_TRUE(prefer_p384(*client));
    SSL_CTX_set1_groups_list(server.get(), "P-256");

    const auto weak_curves = connect(*client, *server);
    EXPECT_EQ(weak_curves.key_exchange, "prime256v1");
    EXPECT_EQ(weak_curves.csms_certificate_chain, std::vector<std::string>{"prime256v1"});
    EXPECT_EQ(weak_curves.to_string(), "key exchange: prime256v1; CSMS certificate chain: prime256v1");
}

TEST_P(TlsCurves, X25519IsWeak) {
    const Chain csms("csms", Role::Server, {"P-384", "P-384"});
    const auto client = make_client_ctx(csms);
    const auto server = make_server_ctx(csms);
    ASSERT_TRUE(prefer_p384(*client));
    SSL_CTX_set1_groups_list(server.get(), "X25519");

    EXPECT_EQ(connect(*client, *server).to_string(), "key exchange: X25519");
}

TEST_P(TlsCurves, P256RootOfAP384LeafIsFound) {
    const Chain csms("csms", Role::Server, {"P-384", "P-384", "P-256"});
    const auto client = make_client_ctx(csms);
    const auto server = make_server_ctx(csms);
    ASSERT_TRUE(prefer_p384(*client));
    SSL_CTX_set1_groups_list(server.get(), "P-384");

    EXPECT_EQ(connect(*client, *server).to_string(), "CSMS certificate chain: prime256v1");
}

TEST_P(TlsCurves, ClientCertificateIsChecked) {
    const Chain csms("csms", Role::Server, {"P-384", "P-384"});
    const Chain station("station", Role::Client, {"P-256", "P-384"});
    const auto client = make_client_ctx(csms);
    const auto server = make_server_ctx(csms);
    ASSERT_TRUE(prefer_p384(*client));
    station.use_in(*client);
    station.trust_in(*server);
    // In TLS 1.2 the groups of the server also limit the curve of the client certificate
    SSL_CTX_set1_groups_list(server.get(), "P-384:P-256");

    EXPECT_EQ(connect(*client, *server).to_string(), "client certificate: prime256v1");
}

TEST_P(TlsCurves, RsaIsNotReported) {
    const Chain csms("csms", Role::Server, {"RSA", "RSA"});
    const auto client = make_client_ctx(csms);
    const auto server = make_server_ctx(csms);
    ASSERT_TRUE(prefer_p384(*client));
    SSL_CTX_set1_groups_list(server.get(), "P-384");

    EXPECT_TRUE(connect(*client, *server).empty());
}

TEST(TlsCurvesHybrid, HybridKeyExchangeIsPreferredAndNotWeak) {
    const Chain csms("csms", Role::Server, {"P-384", "P-384"});
    const auto client = make_client_ctx(csms);
    const auto server = make_server_ctx(csms);
    if (SSL_CTX_set1_groups_list(server.get(), "P-256:P-384:X25519MLKEM768") != 1) {
        GTEST_SKIP() << "OpenSSL does not support hybrid key exchange";
    }
    ASSERT_TRUE(prefer_p384(*client));

    Connection connection(*client, *server);
    ASSERT_TRUE(connection.handshake());
    EXPECT_NE(SSL_get_negotiated_group(connection.client.get()), NID_secp384r1);
    EXPECT_TRUE(find_weak_curves(*connection.client).empty());
}

TEST(TlsCurvesWarning, IsLoggedOncePerFinding) {
    const Chain csms("csms", Role::Server, {"P-256", "P-256"});
    const auto client = make_client_ctx(csms);
    const auto server = make_server_ctx(csms);

    SSL_CTX_set1_groups_list(server.get(), "P-256");
    Connection first(*client, *server);
    ASSERT_TRUE(first.handshake());
    EXPECT_TRUE(warn_about_weak_curves(*first.client));
    EXPECT_FALSE(warn_about_weak_curves(*first.client));

    Connection reconnected(*client, *server);
    ASSERT_TRUE(reconnected.handshake());
    EXPECT_FALSE(warn_about_weak_curves(*reconnected.client));

    SSL_CTX_set1_groups_list(server.get(), "X25519");
    Connection other_curve(*client, *server);
    ASSERT_TRUE(other_curve.handshake());
    EXPECT_TRUE(warn_about_weak_curves(*other_curve.client));
}

} // namespace ocpp::tls
