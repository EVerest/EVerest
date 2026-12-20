// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "resume_policy.hpp"

#include <algorithm>

namespace ocpp_multi::resume_policy {

bool TransactionResumptionPolicy::operator==(const TransactionResumptionPolicy& other) const {
    return allow_resumption == other.allow_resumption and allow_energy_transfer == other.allow_energy_transfer and
           max_outage_s == other.max_outage_s and random_delay_range_s == other.random_delay_range_s;
}

TransactionResumptionPolicy ocpp21_policy(const int resumption_timeout_s, const bool allow_energy_transfer,
                                          const int random_range_s) {
    TransactionResumptionPolicy policy;
    policy.allow_resumption = resumption_timeout_s > 0;
    policy.allow_energy_transfer = allow_energy_transfer;
    policy.max_outage_s = std::max(resumption_timeout_s, 0);
    policy.random_delay_range_s = std::max(random_range_s, 0);
    return policy;
}

TransactionResumptionPolicy resume_transactions_on_boot_policy(const bool resume_transactions_on_boot) {
    TransactionResumptionPolicy policy;
    policy.allow_resumption = resume_transactions_on_boot;
    policy.allow_energy_transfer = true;
    return policy;
}

std::optional<TransactionResumptionPolicy>
policy_for_ocpp_version(const std::optional<TransactionResumptionPolicy>& ocpp21,
                        const TransactionResumptionPolicy& resume_transactions_on_boot,
                        const ocpp::OcppProtocolVersion connected,
                        const std::vector<ocpp::OcppProtocolVersion>& supported) {
    if (not ocpp21.has_value() or ocpp21.value() == resume_transactions_on_boot) {
        return resume_transactions_on_boot;
    }
    if (connected == ocpp::OcppProtocolVersion::v21) {
        return ocpp21;
    }
    if (connected != ocpp::OcppProtocolVersion::Unknown) {
        return resume_transactions_on_boot;
    }
    const auto supports = [&supported](const ocpp::OcppProtocolVersion version) {
        return std::find(supported.begin(), supported.end(), version) != supported.end();
    };
    if (not supports(ocpp::OcppProtocolVersion::v21)) {
        return resume_transactions_on_boot;
    }
    if (supports(ocpp::OcppProtocolVersion::v201)) {
        return std::nullopt;
    }
    return ocpp21;
}

} // namespace ocpp_multi::resume_policy
