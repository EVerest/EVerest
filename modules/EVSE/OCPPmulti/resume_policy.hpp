// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <optional>

#include <ocpp/common/types.hpp>
#include <ocpp/v2/ocpp_enums.hpp>
#include <ocpp/v2/ocpp_types.hpp>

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

/// \brief The policy of TxCtrlr.ResumptionTimeout, AllowEnergyTransferResumption and
/// EnergyTransferResumptionRandomRange, which OCPP 2.1 defines and which apply with OCPP 2.0.1 as well
/// \details A timeout of 0 (or less) means that transactions are not resumed (E17.FR.01, FR.20), otherwise it is the
/// longest outage after which a transaction is resumed (FR.10). Negative values count as 0.
TransactionResumptionPolicy resumption_policy(int resumption_timeout_s, bool allow_energy_transfer, int random_range_s);

/// \brief Whether a resumed transaction is reported with trigger reason TxResumed (B13.FR.30, E17.FR.14)
/// \details TxResumed exists in OCPP 2.1 only. \p connected is the version of the current connection, Unknown while not
/// connected: a transaction is resumed at startup, usually before the connection. Then TxResumed is reported; if the
/// CSMS selects OCPP 2.0.1, libocpp replaces the trigger reason of the queued event.
bool report_tx_resumed(ocpp::OcppProtocolVersion connected);

/// \brief Stop reason of a transaction that an unexpected restart interrupted
/// \details E17.FR.21: a power loss ends the transaction with PowerLoss. E17.FR.22: a restart that the station caused
/// itself (software fault, watchdog, reset) ends it with Reboot. \p reported is the reason EvseManager reported. It
/// tells a power loss (PowerLoss) from a restart with power (Reboot); Other (a different EV after the restart),
/// EVDisconnected (the EV left during a reset with resumption, B13) and the reason of a stop requested before the
/// restart (e.g. Remote) are kept as well. A watchdog or a reset looks like
/// a power loss to EvseManager, so a \p boot_reason that names such a cause turns PowerLoss into Reboot. Without a
/// reported reason (EvseManager did not report the transaction) only \p boot_reason decides; a power up and an
/// unknown cause count as a power loss.
ocpp::v2::ReasonEnum stop_reason_after_restart(ocpp::v2::BootReasonEnum boot_reason,
                                               std::optional<ocpp::v2::ReasonEnum> reported = std::nullopt);

/// \brief Whether \p stop_reason, returned by stop_reason_after_restart(), is that of a stop requested before the
/// restart. The transaction ends with the trigger reason of the request then.
bool stop_was_requested(ocpp::v2::ReasonEnum stop_reason);

/// \brief Trigger reason for ending a transaction that an unexpected restart interrupted (E17.FR.21, E17.FR.22)
ocpp::v2::TriggerReasonEnum trigger_reason_after_restart();

/// \brief Meter value for TransactionEvent(Ended) of a transaction that an unexpected restart interrupted
/// \details \p reading is the meter value EvseManager reported with TransactionFinished after the restart. No energy
/// flows while the station is off, so it is the value at the end of the transaction. Without a reading the meter value
/// has no sampled values. It gets \p end_time, the end of the transaction EvseManager reported, and the context
/// Transaction.End.
ocpp::v2::MeterValue end_meter_value(const std::optional<ocpp::v2::MeterValue>& reading,
                                     const ocpp::DateTime& end_time);

/// \brief Sampled values with the signed records of the interrupted part of a resumed transaction, for
/// TransactionEvent(Updated, TxResumed)
/// \details On resume EvseManager closes the meter transaction of the interrupted part and starts a new one, so that
/// each part has its own signed record. The closed record gets the context Interruption.Begin, a start record that the
/// meter returned only with the stop gets Transaction.Begin. Their value is \p energy_import_Wh, the reading after the
/// restart: no energy flows while the station is off.
/// \return std::nullopt if there is no signed record
std::optional<ocpp::v2::MeterValue>
signed_interruption_values(float energy_import_Wh, const ocpp::DateTime& timestamp,
                           const std::optional<ocpp::v2::SignedMeterValue>& interrupted_start,
                           const std::optional<ocpp::v2::SignedMeterValue>& interrupted);

/// \brief Charging state a resumed transaction is reported in
/// \details The state before the restart, except: if EvseManager resumed it paused by the EVSE (\p paused_by_evse: no
/// energy transfer allowed, E17.FR.12, E17.FR.13, or during the random delay, E17.FR.18), Charging and SuspendedEV
/// become SuspendedEVSE. Of the pauses of the EVSE only one by pause_charging survives the restart (not, for example,
/// the pause before a Reset ImmediateAndResume, B13), so SuspendedEVSE becomes Charging if EvseManager resumed without
/// a pause. A transaction is resumed only with the EV plugged in, so Idle or an unknown state becomes EVConnected.
ocpp::v2::ChargingStateEnum resumed_charging_state(const std::optional<ocpp::v2::ChargingStateEnum>& previous_state,
                                                   bool paused_by_evse);

} // namespace ocpp_multi::resume_policy
