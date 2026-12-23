// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <chrono>
#include <optional>
#include <set>
#include <string>

#include <date/tz.h>
#include <nlohmann/json.hpp>

#include <generated/types/authorization.hpp>
#include <generated/types/evse_manager.hpp>
#include <generated/types/powermeter.hpp>
#include <generated/types/units_signed.hpp>

namespace module {

/// \brief Situation that ended the previous run while a transaction was active
enum class ResumeSituation {
    PowerLoss, ///< boot ID changed, no clean shutdown
    Crash,     ///< same boot ID, no clean shutdown
    Restart,   ///< same boot ID, clean shutdown
    Reboot,    ///< boot ID changed, clean shutdown
    Unknown,   ///< a boot ID is missing
};

using ResumeSituations = std::set<ResumeSituation>;

std::string resume_situation_to_string(ResumeSituation situation);

/// \brief Parse the comma-separated config value resume_transaction_on_startup
/// \returns the situations in which a transaction is resumed, empty for "Never", std::nullopt if the value is invalid
std::optional<ResumeSituations> parse_resume_situations(const std::string& value);

/// \brief Limits a CSMS sets on resuming a transaction after an unexpected restart (e.g. OCPP 2.1 E17)
struct ResumptionPolicy {
    bool allow_energy_transfer{true};
    /// zero adds no limit to resume_transaction_max_outage_s
    std::chrono::seconds max_outage{0};
    /// upper bound of the random delay before energy transfer continues, zero for none (e.g. OCPP 2.1 E17.FR.18)
    std::chrono::seconds random_delay_range{0};
    /// false: the transaction is not resumed after an unexpected restart (e.g. OCPP 2.1 TxCtrlr.ResumptionTimeout 0)
    bool allow_resumption{true};
};

/// \brief Id token of a stored transaction. Only hashes of the token values are kept.
struct StoredIdToken {
    /// everest::helpers::id_token_match_hash() of the token value
    std::string hash;
    std::optional<std::string> parent_hash;
    types::authorization::IdTokenType type{types::authorization::IdTokenType::Local};
    types::authorization::AuthorizationType authorization_type{types::authorization::AuthorizationType::RFID};
};

StoredIdToken to_stored_id_token(const types::authorization::ProvidedIdToken& token);

/// \brief The token a resumed transaction is announced with: the stored types and an empty value
types::authorization::ProvidedIdToken to_resumed_id_token(const StoredIdToken& token);

/// \brief Transaction record kept in persistent storage while a transaction is active
struct StoredTransaction {
    std::string session_uuid;
    std::optional<StoredIdToken> id_token;
    /// stored as trimmed_start_meter_value()
    std::optional<types::powermeter::Powermeter> start_meter_value;
    std::optional<std::string> transaction_started_at;
    std::optional<std::string> last_alive;
    std::optional<std::string> boot_id;
    bool clean_shutdown{false};
    /// set when an OCPP reset that keeps the transaction is about to restart the system
    bool resume_after_reset{false};
    /// with resume_after_reset: the resumed transaction stays paused by the EVSE
    bool energy_transfer_paused{false};
    /// energy transfer is paused by pause_charging; the resumed transaction stays paused until resume_charging
    bool paused_externally{false};
    /// reason of a requested stop; the transaction ends with it and is never resumed
    std::optional<types::evse_manager::StopTransactionReason> stop_requested;
    /// ResumptionPolicy in force when the record was written
    bool allow_energy_transfer_resumption{true};
    bool allow_resumption{true};
    std::optional<std::chrono::seconds> max_outage;
    std::optional<std::chrono::seconds> random_delay_range;
    /// evcc_id_match_hash() of the EVCCID the EV reported during the transaction (ISO 15118)
    std::optional<std::string> evcc_id_hash;
};

/// \brief The part of a start meter value that is stored: the timestamp and the energy registers. A signed meter
/// value can contain the id token in plain text (OCMF).
types::powermeter::Powermeter trimmed_start_meter_value(const types::powermeter::Powermeter& meter_value);

void to_json(nlohmann::json& j, const StoredTransaction& t);
void from_json(const nlohmann::json& j, StoredTransaction& t);

void apply_resumption_policy(StoredTransaction& transaction, const ResumptionPolicy& policy);

/// \brief everest::helpers::id_token_match_hash() of an EVCCID without the separators ':' and '-', so that
/// "AA:BB:CC:DD:EE:FF" and "aabbccddeeff" match
std::string evcc_id_match_hash(const std::string& evcc_id);

/// \brief Whether the EV has to be identified by its EVCCID before the transaction is resumed: the EV reported one
/// during the transaction
bool resume_requires_ev_identification(const StoredTransaction& transaction);

/// \brief Whether the resumed transaction starts paused by the EVSE
/// \param ev_identified the EV was identified as the one that started the transaction (matching EVCCID)
/// \param resume_unidentified_ev energy transfer may continue for an EV that is not identified (config option
/// resume_transaction_unidentified_ev)
bool resumes_paused(const StoredTransaction& transaction, bool ev_identified = true,
                    bool resume_unidentified_ev = true);

/// \brief Upper bound of the random delay before energy transfer continues in the resumed transaction
/// \returns zero if there is no delay: none is configured, the transaction resumes paused anyway, or it is resumed
/// after a reset with resumption
std::chrono::seconds resume_random_delay_range(const StoredTransaction& transaction, bool ev_identified = true,
                                               bool resume_unidentified_ev = true);

/// \brief The meter transaction of the interrupted part of a resumed transaction, closed on resume. A new one starts
/// for the resumed part, so that the transaction has one signed record per part (e.g. German calibration law).
struct InterruptedMeterTransaction {
    /// the signed start record, if the power meter returns it only with the stop
    std::optional<types::units_signed::SignedMeterValue> start_signed_meter_value;
    /// the signed record of the interrupted part
    std::optional<types::units_signed::SignedMeterValue> signed_meter_value;
};

/// \brief The data of the TransactionResumed event
/// \param latest_meter_value used as start meter value if the record has none
types::evse_manager::TransactionResumed to_transaction_resumed(const StoredTransaction& transaction,
                                                               const types::powermeter::Powermeter& latest_meter_value,
                                                               bool paused_by_evse,
                                                               const InterruptedMeterTransaction& interrupted);

ResumeSituation detect_resume_situation(const StoredTransaction& stored,
                                        const std::optional<std::string>& current_boot_id);

struct ResumeLimits {
    ResumeSituations situations;
    /// zero disables the limit
    std::chrono::seconds max_outage{0};
    bool valid_configuration{true};
};

struct ResumeDecision {
    bool resume{false};
    std::string reason;
    ResumeSituation situation{ResumeSituation::Unknown};
};

ResumeDecision decide_resume(const StoredTransaction& stored, const std::optional<std::string>& current_boot_id,
                             const ResumeLimits& limits, std::chrono::time_point<date::utc_clock> now);

/// \brief Reason a transaction of the previous run ends with when it is not resumed: PowerLoss after a power loss or
/// in an unknown situation, Reboot after a restart without power loss (OCPP 2.1 E17.FR.21, E17.FR.22)
types::evse_manager::StopTransactionReason stop_reason_after_restart(ResumeSituation situation);

/// \brief Boot ID of the running kernel, std::nullopt if it cannot be read
std::optional<std::string> read_boot_id();

} // namespace module
