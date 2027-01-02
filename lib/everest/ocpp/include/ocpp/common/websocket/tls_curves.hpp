// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <optional>
#include <string>
#include <vector>

#include <openssl/ssl.h>

namespace ocpp::tls {

/// \brief Elliptic curves with less than 192 bits of security that secure a TLS connection
struct WeakCurves {
    std::optional<std::string> key_exchange;
    std::optional<std::string> client_certificate;
    std::vector<std::string> csms_certificate_chain; ///< each curve once, from the leaf to the root

    bool empty() const;
    std::string to_string() const;
};

/// \brief Lets \p ctx offer the key exchange \p groups in this order, leaving out those OpenSSL does not support
/// \return false if none is supported
bool set_groups(SSL_CTX& ctx, const std::vector<std::string>& groups);

/// \brief Same as set_groups() for \p signature_algorithms
bool set_signature_algorithms(SSL_CTX& ctx, const std::vector<std::string>& signature_algorithms);

/// \brief Makes \p ctx offer P-384 and SHA-384 ahead of weaker curves and hashes, and hybrid post-quantum key exchange
/// ahead of both if OpenSSL supports it. Nothing that OpenSSL offers by default is removed
/// \return false if OpenSSL rejects the preferences
bool prefer_p384(SSL_CTX& ctx);

/// \brief Finds the weak curves of the established connection \p ssl of a TLS client. Hybrid post-quantum key exchange
/// counts as strong, whichever curve it includes
WeakCurves find_weak_curves(const SSL& ssl);

/// \brief Logs a warning if the established connection \p ssl uses weak curves, once per process for the same curves
/// \return true if the warning was logged
bool warn_about_weak_curves(const SSL& ssl);

} // namespace ocpp::tls
