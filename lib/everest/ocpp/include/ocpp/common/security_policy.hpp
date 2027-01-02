// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <optional>
#include <string>

namespace ocpp {

/// \brief TLS settings of the connection to the CSMS that OCA defines in its Security Operations Guide
enum class SecurityPolicy {
    Tls12_2020, ///< the TLS requirements of OCPP 1.6, 2.0.1 and 2.1
    Tls12_2025,
    Tls13_2025,
};

/// \brief The security policy that is requested, and the one the station used last to connect to the CSMS
struct SecurityPolicyState {
    SecurityPolicy requested{SecurityPolicy::Tls12_2020};
    SecurityPolicy active{SecurityPolicy::Tls12_2020};

    bool change_pending() const {
        return requested != active;
    }
};

namespace conversions {
/// \brief The name OCA gives to \p policy, for example "OCPP-TLS12-2020"
std::string security_policy_to_string(SecurityPolicy policy);

/// \return std::nullopt if \p name is not the name of a supported policy
std::optional<SecurityPolicy> string_to_security_policy(const std::string& name);
} // namespace conversions

} // namespace ocpp
