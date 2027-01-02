// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <gtest/gtest.h>

#include <algorithm>

#include <ocpp/common/websocket/tls_curves.hpp>
#include <ocpp/common/websocket/tls_policy.hpp>

#include "tls_test_utils.hpp"

namespace ocpp::tls {

using namespace testing;

class TlsPolicy : public ::testing::TestWithParam<SecurityPolicy> {
protected:
    ClientState state;

    Ptr<SSL_CTX> make_client(const Chain& csms, bool prefer_p256) {
        auto client = make_client_ctx(csms);
        EXPECT_TRUE(apply_policy(*client, GetParam(), prefer_p256));
        track_handshakes(*client, GetParam(), state);
        return client;
    }

    static bool is_2025() {
        return GetParam() != SecurityPolicy::Tls12_2020;
    }
};

INSTANTIATE_TEST_SUITE_P(Policies, TlsPolicy,
                         ::testing::Values(SecurityPolicy::Tls12_2020, SecurityPolicy::Tls12_2025,
                                           SecurityPolicy::Tls13_2025),
                         [](const auto& info) {
                             auto name = conversions::security_policy_to_string(info.param);
                             name.erase(std::remove(name.begin(), name.end(), '-'), name.end());
                             return name;
                         });

TEST_P(TlsPolicy, NameIsConvertedBothWays) {
    EXPECT_EQ(conversions::string_to_security_policy(conversions::security_policy_to_string(GetParam())), GetParam());
    EXPECT_FALSE(conversions::string_to_security_policy("OCPP-TLS11-2010").has_value());
}

TEST_P(TlsPolicy, P256AndP384ServersAreAccepted) {
    for (const std::string curve : {"P-256", "P-384"}) {
        const Chain csms("csms", Role::Server, {curve, curve});
        const auto client = make_client(csms, false);
        const auto server = make_server_ctx(csms);
        SSL_CTX_set1_groups_list(server.get(), curve.c_str());

        Connection connection(*client, *server);
        ASSERT_TRUE(connection.handshake()) << curve;
        EXPECT_FALSE(find_policy_violation(*connection.client, GetParam()).has_value()) << curve;
        EXPECT_EQ(find_weak_curves(*connection.client).empty(), curve == "P-384") << curve;
    }
}

TEST_P(TlsPolicy, PreferenceSelectsTheCurve) {
    const Chain csms("csms", Role::Server, {"P-384", "P-384"});
    const auto server = make_server_ctx(csms);
    SSL_CTX_set1_groups_list(server.get(), "P-256:P-384");

    for (const bool prefer_p256 : {false, true}) {
        const auto client = make_client(csms, prefer_p256);
        Connection connection(*client, *server);
        ASSERT_TRUE(connection.handshake());
        EXPECT_EQ(find_weak_curves(*connection.client).key_exchange.has_value(), prefer_p256);
    }
}

TEST_P(TlsPolicy, Tls12OnlyServer) {
    const Chain csms("csms", Role::Server, {"P-384", "P-384"});
    const auto client = make_client(csms, false);
    const auto server = make_server_ctx(csms);
    SSL_CTX_set_max_proto_version(server.get(), TLS1_2_VERSION);

    Connection connection(*client, *server);
    const bool accepted = GetParam() != SecurityPolicy::Tls13_2025;
    EXPECT_EQ(connection.handshake(), accepted);
    EXPECT_EQ(state.negotiation_failure,
              accepted ? std::nullopt : std::make_optional(ConnectionFailedReason::InvalidTLSVersion));
}

TEST_P(TlsPolicy, RsaKeyTransportIsOnlyAllowedIn2020) {
    const Chain csms("csms", Role::Server, {"RSA", "RSA"});
    const auto client = make_client(csms, false);
    const auto server = make_server_ctx(csms);
    SSL_CTX_set_max_proto_version(server.get(), TLS1_2_VERSION);
    SSL_CTX_set_cipher_list(server.get(), "AES256-GCM-SHA384");

    Connection connection(*client, *server);
    EXPECT_EQ(connection.handshake(), !is_2025());
    if (GetParam() == SecurityPolicy::Tls12_2025) {
        EXPECT_EQ(state.negotiation_failure, ConnectionFailedReason::InvalidTLSCipherSuite);
    }
}

TEST_P(TlsPolicy, X25519OnlyServerIsOnlyAllowedIn2020) {
    const Chain csms("csms", Role::Server, {"P-384", "P-384"});
    const auto client = make_client(csms, false);
    const auto server = make_server_ctx(csms);
    SSL_CTX_set1_groups_list(server.get(), "X25519");

    Connection connection(*client, *server);
    EXPECT_EQ(connection.handshake(), !is_2025());
}

TEST_P(TlsPolicy, ServerAuthIsRequiredFrom2025On) {
    const Chain csms("csms", Role::WithoutExtendedKeyUsage, {"P-384", "P-384"});
    const auto client = make_client(csms, false);
    const auto server = make_server_ctx(csms);

    Connection connection(*client, *server);
    ASSERT_TRUE(connection.handshake());
    const auto violation = find_policy_violation(*connection.client, GetParam());
    ASSERT_EQ(violation.has_value(), is_2025());
    if (violation.has_value()) {
        EXPECT_EQ(violation->reason, ConnectionFailedReason::InvalidCSMSCertificate);
    }
}

TEST_P(TlsPolicy, ExtendedMasterSecretIsRequiredFrom2025On) {
    if (GetParam() == SecurityPolicy::Tls13_2025) {
        GTEST_SKIP() << "TLS 1.3 always includes the handshake in its secrets";
    }
    const Chain csms("csms", Role::Server, {"P-384", "P-384"});
    const auto client = make_client(csms, false);
    const auto server = make_server_ctx(csms);
    SSL_CTX_set_max_proto_version(server.get(), TLS1_2_VERSION);
    SSL_CTX_set_options(server.get(), SSL_OP_NO_EXTENDED_MASTER_SECRET);

    Connection connection(*client, *server);
    ASSERT_TRUE(connection.handshake());
    EXPECT_EQ(find_policy_violation(*connection.client, GetParam()).has_value(), is_2025());
}

TEST_P(TlsPolicy, SessionsAreKeptFrom2025On) {
    const Chain csms("csms", Role::Server, {"P-384", "P-384"});
    const auto client = make_client(csms, false);
    const auto server = make_server_ctx(csms);

    Connection connection(*client, *server);
    ASSERT_TRUE(connection.handshake());
    connection.process_post_handshake_messages();
    EXPECT_EQ(state.session.empty(), !is_2025());
}

class TlsPqcPolicy : public ::testing::Test {
protected:
    static constexpr auto POLICY = SecurityPolicy::Pqc_2026;

    void SetUp() override {
        if (!is_policy_supported(POLICY)) {
            GTEST_SKIP() << "OpenSSL lacks quantum-safe algorithms";
        }
    }

    static Ptr<SSL_CTX> make_client(const Chain& csms) {
        auto client = make_client_ctx(csms);
        EXPECT_TRUE(apply_policy(*client, POLICY, false));
        return client;
    }
};

TEST_F(TlsPqcPolicy, NameIsConvertedBothWays) {
    EXPECT_EQ(conversions::security_policy_to_string(POLICY), "OCPP-PQC-2026");
    EXPECT_EQ(conversions::string_to_security_policy("OCPP-PQC-2026"), POLICY);
}

TEST_F(TlsPqcPolicy, MutualAuthenticationWithMlDsa) {
    const Chain csms("csms", Role::Server, {"ML-DSA-65", "ML-DSA-65", "ML-DSA-87"});
    const Chain station("station", Role::Client, {"ML-DSA-65", "ML-DSA-65"});

    for (const std::string group : {"SecP384r1MLKEM1024", "SecP256r1MLKEM768", "X25519MLKEM768"}) {
        const auto client = make_client(csms);
        station.use_in(*client);
        const auto server = make_server_ctx(csms);
        station.trust_in(*server);
        SSL_CTX_set1_groups_list(server.get(), group.c_str());

        Connection connection(*client, *server);
        ASSERT_TRUE(connection.handshake()) << group;
        EXPECT_EQ(std::string(SSL_get_cipher_name(connection.client.get())), "TLS_AES_256_GCM_SHA384");
        EXPECT_FALSE(find_policy_violation(*connection.client, POLICY).has_value());
        EXPECT_TRUE(find_weak_curves(*connection.client).empty());
    }
}

TEST_F(TlsPqcPolicy, ClassicalServersAreRefused) {
    const Chain classical("csms", Role::Server, {"P-384", "P-384"});
    const auto client = make_client(classical);
    Connection with_classical_certificate(*client, *make_server_ctx(classical));
    EXPECT_FALSE(with_classical_certificate.handshake());

    const Chain quantum_safe("csms", Role::Server, {"ML-DSA-65", "ML-DSA-65"});
    const auto server = make_server_ctx(quantum_safe);
    SSL_CTX_set1_groups_list(server.get(), "P-384:X25519");
    Connection with_classical_key_exchange(*make_client(quantum_safe), *server);
    EXPECT_FALSE(with_classical_key_exchange.handshake());
}

TEST_F(TlsPqcPolicy, ClassicalCaIsRefused) {
    const Chain csms("csms", Role::Server, {"ML-DSA-65", "P-384"});
    Connection connection(*make_client(csms), *make_server_ctx(csms));
    if (connection.handshake()) {
        const auto violation = find_policy_violation(*connection.client, POLICY);
        ASSERT_TRUE(violation.has_value());
        EXPECT_EQ(violation->reason, ConnectionFailedReason::InvalidCSMSCertificate);
    }
}

} // namespace ocpp::tls
