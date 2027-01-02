// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <ocpp/common/security_policy.hpp>

#include <stdexcept>

namespace ocpp {

CertificateSigningUseEnum client_certificate_type(SecurityPolicy policy) {
    return (policy == SecurityPolicy::Pqc_2026) ? CertificateSigningUseEnum::ChargingStationPqcCertificate
                                                : CertificateSigningUseEnum::ChargingStationCertificate;
}

namespace conversions {

std::string security_policy_to_string(SecurityPolicy policy) {
    switch (policy) {
    case SecurityPolicy::Tls12_2020:
        return "OCPP-TLS12-2020";
    case SecurityPolicy::Tls12_2025:
        return "OCPP-TLS12-2025";
    case SecurityPolicy::Tls13_2025:
        return "OCPP-TLS13-2025";
    case SecurityPolicy::Pqc_2026:
        return "OCPP-PQC-2026";
    }
    throw std::out_of_range("No known string conversion for provided enum of type SecurityPolicy");
}

std::optional<SecurityPolicy> string_to_security_policy(const std::string& name) {
    for (const auto policy : {SecurityPolicy::Tls12_2020, SecurityPolicy::Tls12_2025, SecurityPolicy::Tls13_2025,
                              SecurityPolicy::Pqc_2026}) {
        if (security_policy_to_string(policy) == name) {
            return policy;
        }
    }
    return std::nullopt;
}

} // namespace conversions

} // namespace ocpp
