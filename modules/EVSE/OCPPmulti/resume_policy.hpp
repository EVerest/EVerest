// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <optional>
#include <vector>

#include <ocpp/common/types.hpp>

/// \brief Decisions about transactions that were active when the charging station restarted unexpectedly (OCPP 2.1
/// E17), free of module state
namespace ocpp_multi::resume_policy {

/// \brief Limits that EvseManager applies when it decides at startup whether a transaction is resumed
/// (set_transaction_resumption_policy)
struct TransactionResumptionPolicy {
    bool allow_resumption{false};
    bool allow_energy_transfer{false};
    int max_outage_s{0};
    int random_delay_range_s{0};

    bool operator==(const TransactionResumptionPolicy& other) const;
};

/// \brief The policy of OCPP 2.1 TxCtrlr.ResumptionTimeout, AllowEnergyTransferResumption and
/// EnergyTransferResumptionRandomRange
/// \details A timeout of 0 (or less) means that transactions are not resumed (E17.FR.01, FR.20), otherwise it is the
/// longest outage after which a transaction is resumed (FR.10). Negative values count as 0.
TransactionResumptionPolicy ocpp21_policy(int resumption_timeout_s, bool allow_energy_transfer, int random_range_s);

/// \brief The policy of InternalCtrlr.ResumeTransactionsOnBoot: resume with energy transfer, without a limit on the
/// outage and without a random delay
TransactionResumptionPolicy resume_transactions_on_boot_policy(bool resume_transactions_on_boot);

/// \brief The policy to send to EvseManager, given the OCPP version
/// \details The TxCtrlr resumption variables exist in OCPP 2.1 only. With OCPP 2.1 and \p ocpp21 (std::nullopt if
/// TxCtrlr.ResumptionTimeout has no value) the TxCtrlr policy applies; otherwise \p resume_transactions_on_boot.
/// \p connected is the version of the current connection, Unknown while not connected. Before a connection the version
/// is known only if \p supported (InternalCtrlr.SupportedOcppVersions) lists either 2.1 or 2.0.1. If it lists both
/// and the two policies differ, std::nullopt is returned: EvseManager keeps the policy of the last connection.
std::optional<TransactionResumptionPolicy>
policy_for_ocpp_version(const std::optional<TransactionResumptionPolicy>& ocpp21,
                        const TransactionResumptionPolicy& resume_transactions_on_boot,
                        ocpp::OcppProtocolVersion connected, const std::vector<ocpp::OcppProtocolVersion>& supported);

} // namespace ocpp_multi::resume_policy
