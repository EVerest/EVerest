// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <ocpp/common/websocket/tls_policy.hpp>

#include <algorithm>

#include <openssl/tls1.h>
#include <openssl/x509v3.h>

#include <ocpp/common/websocket/tls_curves.hpp>

namespace ocpp::tls {

namespace {
// 112 bits of security: at least RSA-2048, 224 bit elliptic curves and SHA-224
constexpr int SECURITY_LEVEL_112_BITS = 2;

// Allowed by the policies and recommended by BSI TR-02102-2, which the policies refer to
const std::vector<std::string> GROUPS_2025 = {"SecP384r1MLKEM1024", "SecP256r1MLKEM768", "P-384", "P-521", "P-256"};
const std::vector<std::string> SIGNATURE_ALGORITHMS_2025 = {
    "ecdsa_secp384r1_sha384", "ecdsa_secp521r1_sha512", "rsa_pss_pss_sha384",
    "rsa_pss_rsae_sha384",    "rsa_pss_pss_sha512",     "rsa_pss_rsae_sha512",
    "ecdsa_secp256r1_sha256", "rsa_pss_pss_sha256",     "rsa_pss_rsae_sha256"};
const std::vector<std::string> RSA_PKCS1_SIGNATURE_ALGORITHMS = {"RSA+SHA384", "RSA+SHA512", "RSA+SHA256"};

constexpr auto CIPHERS_12_2025 = "ECDHE-ECDSA-AES256-GCM-SHA384:ECDHE-RSA-AES256-GCM-SHA384:"
                                 "ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-GCM-SHA256";
constexpr auto CIPHERS_13_2025 = "TLS_AES_256_GCM_SHA384:TLS_AES_128_GCM_SHA256";

std::vector<std::string> with_p256_first(std::vector<std::string> names) {
    std::stable_partition(names.begin(), names.end(),
                          [](const auto& name) { return name == "P-256" or name == "ecdsa_secp256r1_sha256"; });
    return names;
}

ClientState& state_of(const SSL* ssl) {
    return *static_cast<ClientState*>(SSL_CTX_get_app_data(SSL_get_SSL_CTX(ssl)));
}

int on_new_session(SSL* ssl, SSL_SESSION* session) {
    std::vector<unsigned char> serialized(static_cast<std::size_t>(std::max(i2d_SSL_SESSION(session, nullptr), 0)));
    if (!serialized.empty()) {
        auto* out = serialized.data();
        i2d_SSL_SESSION(session, &out);
        state_of(ssl).session = std::move(serialized);
    }
    return 0; // OpenSSL keeps the ownership of the session
}

void on_info(const SSL* ssl, int where, int value) {
    if ((where & SSL_CB_ALERT) == 0) {
        return;
    }
    switch (value & 0xff) {
    case TLS1_AD_PROTOCOL_VERSION:
        state_of(ssl).negotiation_failure = ConnectionFailedReason::InvalidTLSVersion;
        break;
    case SSL3_AD_HANDSHAKE_FAILURE:
    case TLS1_AD_INSUFFICIENT_SECURITY:
        // Sent by the station itself, these alerts are about the CSMS certificate
        if ((where & SSL_CB_READ) != 0) {
            state_of(ssl).negotiation_failure = ConnectionFailedReason::InvalidTLSCipherSuite;
        }
        break;
    default:
        break;
    }
}
} // namespace

bool apply_policy(SSL_CTX& ctx, SecurityPolicy policy, bool prefer_p256) {
    if (policy == SecurityPolicy::Tls12_2020) {
        return prefer_p256 or prefer_p384(ctx);
    }

    const bool tls13_only = policy == SecurityPolicy::Tls13_2025;
    auto groups = GROUPS_2025;
    auto signature_algorithms = SIGNATURE_ALGORITHMS_2025;
    if (tls13_only) {
        groups.emplace_back("ffdhe3072");
        signature_algorithms.emplace_back("ed25519");
    } else {
        signature_algorithms.insert(signature_algorithms.end(), RSA_PKCS1_SIGNATURE_ALGORITHMS.begin(),
                                    RSA_PKCS1_SIGNATURE_ALGORITHMS.end());
    }
    if (prefer_p256) {
        groups = with_p256_first(std::move(groups));
        signature_algorithms = with_p256_first(std::move(signature_algorithms));
    }

    SSL_CTX_set_security_level(&ctx, SECURITY_LEVEL_112_BITS);
    SSL_CTX_set_options(&ctx, SSL_OP_NO_COMPRESSION);
    SSL_CTX_clear_options(&ctx, SSL_OP_NO_ENCRYPT_THEN_MAC | SSL_OP_NO_EXTENDED_MASTER_SECRET |
                                    SSL_OP_LEGACY_SERVER_CONNECT | SSL_OP_ALLOW_UNSAFE_LEGACY_RENEGOTIATION);

    return SSL_CTX_set_min_proto_version(&ctx, tls13_only ? TLS1_3_VERSION : TLS1_2_VERSION) == 1 and
           SSL_CTX_set_cipher_list(&ctx, CIPHERS_12_2025) == 1 and
           SSL_CTX_set_ciphersuites(&ctx, CIPHERS_13_2025) == 1 and
           (tls13_only or SSL_CTX_set_tlsext_max_fragment_length(&ctx, TLSEXT_max_fragment_length_4096) == 1) and
           set_groups(ctx, groups) and set_signature_algorithms(ctx, signature_algorithms);
}

void track_handshakes(SSL_CTX& ctx, SecurityPolicy policy, ClientState& state) {
    SSL_CTX_set_app_data(&ctx, &state);
    SSL_CTX_set_info_callback(&ctx, on_info);
    if (policy != SecurityPolicy::Tls12_2020) {
        SSL_CTX_set_session_cache_mode(&ctx, SSL_SESS_CACHE_CLIENT | SSL_SESS_CACHE_NO_INTERNAL);
        SSL_CTX_sess_set_new_cb(&ctx, on_new_session);
    }
}

std::optional<PolicyViolation> find_policy_violation(const SSL& ssl, SecurityPolicy policy) {
    if (policy == SecurityPolicy::Tls12_2020) {
        return std::nullopt;
    }
    // OpenSSL takes a non-const pointer for its getters
    auto* handle = const_cast<SSL*>(&ssl); // NOLINT(cppcoreguidelines-pro-type-const-cast)

    if (SSL_version(handle) == TLS1_2_VERSION) {
        if (SSL_get_extms_support(handle) != 1) {
            return PolicyViolation{"the CSMS does not support the Extended Master Secret extension", std::nullopt};
        }
        if (SSL_get_secure_renegotiation_support(handle) != 1) {
            return PolicyViolation{"the CSMS does not support secure renegotiation", std::nullopt};
        }
    }

    auto* csms_certificate = SSL_get0_peer_certificate(handle);
    if (csms_certificate == nullptr or (X509_get_extension_flags(csms_certificate) & EXFLAG_XKUSAGE) == 0 or
        (X509_get_extended_key_usage(csms_certificate) & XKU_SSL_SERVER) == 0) {
        return PolicyViolation{"the CSMS certificate lacks the extended key usage serverAuth",
                               ConnectionFailedReason::InvalidCSMSCertificate};
    }
    return std::nullopt;
}

} // namespace ocpp::tls
