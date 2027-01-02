// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <ocpp/common/websocket/tls_curves.hpp>

#include <algorithm>
#include <array>
#include <memory>
#include <regex>
#include <set>

#include <openssl/ec.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/objects.h>
#include <openssl/x509.h>

#include <everest/logging.hpp>
#include <everest/util/async/monitor.hpp>

namespace ocpp::tls {

namespace {
constexpr int P384_SECURITY_BITS = 192;
// Set by SSL_get_negotiated_group() for groups without a NID, which includes all hybrid groups
constexpr int UNKNOWN_GROUP_FLAG = 0x01000000;

const std::vector<std::string> GROUPS = {
    "X25519MLKEM768", "SecP384r1MLKEM1024", "SecP256r1MLKEM768", "P-384", "P-521", "X448", "X25519",
    "P-256",          "ffdhe3072",          "ffdhe2048"};

const std::vector<std::string> SIGNATURE_ALGORITHMS = {"mldsa65",
                                                       "mldsa87",
                                                       "mldsa44",
                                                       "ecdsa_secp384r1_sha384",
                                                       "ecdsa_secp521r1_sha512",
                                                       "ed448",
                                                       "rsa_pss_pss_sha384",
                                                       "rsa_pss_rsae_sha384",
                                                       "rsa_pss_pss_sha512",
                                                       "rsa_pss_rsae_sha512",
                                                       "RSA+SHA384",
                                                       "RSA+SHA512",
                                                       "ecdsa_secp256r1_sha256",
                                                       "ed25519",
                                                       "rsa_pss_pss_sha256",
                                                       "rsa_pss_rsae_sha256",
                                                       "RSA+SHA256",
                                                       "ecdsa_brainpoolP384r1tls13_sha384",
                                                       "ecdsa_brainpoolP512r1tls13_sha512",
                                                       "ecdsa_brainpoolP256r1tls13_sha256",
                                                       "ECDSA+SHA224",
                                                       "RSA+SHA224"};

/// \brief Joins the \p names that \p is_supported, since OpenSSL rejects a list with an unknown name as a whole
template <typename Predicate>
std::string join_supported(const std::vector<std::string>& names, const Predicate& is_supported) {
    std::string list;
    for (const auto& name : names) {
        if (!is_supported(name)) {
            continue;
        }
        if (!list.empty()) {
            list += ':';
        }
        list += name;
    }
    return list;
}

std::optional<std::string> weak_curve_name(int group_nid) {
    if (group_nid == NID_undef or (group_nid & UNKNOWN_GROUP_FLAG) != 0) {
        return std::nullopt;
    }
    if (group_nid == NID_X25519) {
        return OBJ_nid2sn(group_nid);
    }
    const std::unique_ptr<EC_GROUP, decltype(&EC_GROUP_free)> group(EC_GROUP_new_by_curve_name(group_nid),
                                                                    &EC_GROUP_free);
    if (group == nullptr or EC_GROUP_order_bits(group.get()) / 2 >= P384_SECURITY_BITS) {
        return std::nullopt;
    }
    return OBJ_nid2sn(group_nid);
}

std::optional<std::string> weak_curve_name(const X509* certificate) {
    const EVP_PKEY* key = (certificate != nullptr) ? X509_get0_pubkey(certificate) : nullptr;
    if (key == nullptr) {
        return std::nullopt;
    }
    if (EVP_PKEY_is_a(key, "ED25519") == 1) {
        return "ED25519";
    }
    if (EVP_PKEY_is_a(key, "EC") != 1 or EVP_PKEY_get_security_bits(key) >= P384_SECURITY_BITS) {
        return std::nullopt;
    }
    std::array<char, 64> name{};
    std::size_t length = 0;
    if (EVP_PKEY_get_group_name(key, name.data(), name.size(), &length) != 1) {
        return "unnamed curve";
    }
    return std::string(name.data(), length);
}
} // namespace

bool WeakCurves::empty() const {
    return !key_exchange.has_value() and !client_certificate.has_value() and csms_certificate_chain.empty();
}

std::string WeakCurves::to_string() const {
    std::string result;
    const auto append = [&result](const std::string& text) { result += (result.empty() ? "" : "; ") + text; };

    if (key_exchange.has_value()) {
        append("key exchange: " + key_exchange.value());
    }
    if (client_certificate.has_value()) {
        append("client certificate: " + client_certificate.value());
    }
    if (!csms_certificate_chain.empty()) {
        std::string curves;
        for (const auto& curve : csms_certificate_chain) {
            curves += (curves.empty() ? "" : ", ") + curve;
        }
        append("CSMS certificate chain: " + curves);
    }
    return result;
}

bool set_groups(SSL_CTX& ctx, const std::vector<std::string>& groups) {
    auto list = join_supported(
        groups, [&ctx](const std::string& name) { return SSL_CTX_set1_groups_list(&ctx, name.c_str()) == 1; });
    // From OpenSSL 3.5 on, '*' selects the groups a TLS 1.3 key share is sent for. Otherwise only the first group gets
    // one, which costs an additional round trip with a CSMS that does not support it
    auto with_key_shares = std::regex_replace(list, std::regex("X25519MLKEM768"), "*$&");
    with_key_shares =
        std::regex_replace(with_key_shares, std::regex("\\bP-\\d+"), "*$&", std::regex_constants::format_first_only);
    if (SSL_CTX_set1_groups_list(&ctx, with_key_shares.c_str()) == 1) {
        list = with_key_shares;
    }
    ERR_clear_error(); // left by the names OpenSSL does not know
    return SSL_CTX_set1_groups_list(&ctx, list.c_str()) == 1;
}

bool set_signature_algorithms(SSL_CTX& ctx, const std::vector<std::string>& signature_algorithms) {
    const auto list = join_supported(signature_algorithms, [&ctx](const std::string& name) {
        return SSL_CTX_set1_sigalgs_list(&ctx, name.c_str()) == 1;
    });
    ERR_clear_error();
    return SSL_CTX_set1_sigalgs_list(&ctx, list.c_str()) == 1;
}

bool prefer_p384(SSL_CTX& ctx) {
    return set_groups(ctx, GROUPS) and set_signature_algorithms(ctx, SIGNATURE_ALGORITHMS);
}

WeakCurves find_weak_curves(const SSL& ssl) {
    WeakCurves result;
    // OpenSSL takes a non-const pointer for its getters
    auto* handle = const_cast<SSL*>(&ssl); // NOLINT(cppcoreguidelines-pro-type-const-cast)

    result.key_exchange = weak_curve_name(static_cast<int>(SSL_get_negotiated_group(handle)));
    result.client_certificate = weak_curve_name(SSL_get_certificate(handle));

    const STACK_OF(X509)* chain = SSL_get0_verified_chain(handle);
    for (int i = 0; chain != nullptr and i < sk_X509_num(chain); i++) {
        const auto curve = weak_curve_name(sk_X509_value(chain, i));
        auto& curves = result.csms_certificate_chain;
        if (curve.has_value() and std::find(curves.begin(), curves.end(), curve.value()) == curves.end()) {
            curves.push_back(curve.value());
        }
    }
    return result;
}

bool warn_about_weak_curves(const SSL& ssl) {
    // The websocket is recreated for every network profile, so what was logged already is kept per process
    static everest::lib::util::monitor<std::set<std::string>> logged;

    const auto weak_curves = find_weak_curves(ssl);
    if (weak_curves.empty()) {
        return false;
    }
    const auto description = weak_curves.to_string();
    if (!logged.handle()->insert(description).second) {
        return false;
    }
    EVLOG_warning << "The CSMS connection uses elliptic curves that the Open Charge Alliance recommends phasing out ("
                  << description
                  << "). Migrate to P-384, see OCA-SecAdv-2026-001: "
                     "https://openchargealliance.org/oca-security-advisory-phase-out-of-p-256-in-ocpp-implementations/";
    return true;
}

} // namespace ocpp::tls
