// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <optional>
#include <string>
#include <vector>

#include <openssl/ssl.h>

#include <ocpp/common/security_policy.hpp>
#include <ocpp/common/types.hpp>

namespace ocpp::tls {

/// \brief What a TLS client remembers about its connections to the CSMS
struct ClientState {
    std::vector<unsigned char> session;                        ///< the latest session that can be resumed, serialized
    std::optional<ConnectionFailedReason> negotiation_failure; ///< set if the peers could not agree on TLS settings
};

/// \brief Lets \p ctx offer only what \p policy allows, P-384 first or P-256 first if \p prefer_p256. Replaces the
/// cipher suites of \p ctx, except for OCPP-TLS12-2020
/// \return false if OpenSSL rejects the settings
bool apply_policy(SSL_CTX& ctx, SecurityPolicy policy, bool prefer_p256);

/// \return false if the OpenSSL library lacks algorithms that \p policy requires
bool is_policy_supported(SecurityPolicy policy);

/// \brief Records the handshakes of \p ctx in \p state, which must outlive \p ctx. Sessions are only kept for policies
/// that require session resumption
void track_handshakes(SSL_CTX& ctx, SecurityPolicy policy, ClientState& state);

struct PolicyViolation {
    std::string description;
    std::optional<ConnectionFailedReason> reason;
};

/// \brief Checks the requirements of \p policy that OpenSSL does not enforce in the handshake of \p ssl
std::optional<PolicyViolation> find_policy_violation(const SSL& ssl, SecurityPolicy policy);

} // namespace ocpp::tls
