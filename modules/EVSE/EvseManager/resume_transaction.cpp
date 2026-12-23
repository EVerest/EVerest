// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "resume_transaction.hpp"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <sstream>
#include <vector>

#include <everest/helpers/helpers.hpp>
#include <utils/date.hpp>

namespace module {

namespace {

constexpr auto NEVER = "Never";
constexpr auto ALWAYS = "Always";

std::string trim(const std::string& value) {
    const auto first = value.find_first_not_of(" \t");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = value.find_last_not_of(" \t");
    return value.substr(first, last - first + 1);
}

std::optional<ResumeSituation> situation_from_string(const std::string& value) {
    for (const auto situation :
         {ResumeSituation::PowerLoss, ResumeSituation::Crash, ResumeSituation::Restart, ResumeSituation::Reboot}) {
        if (value == resume_situation_to_string(situation)) {
            return situation;
        }
    }
    return std::nullopt;
}

template <typename T> void optional_from_json(const nlohmann::json& j, const char* key, std::optional<T>& value) {
    if (j.contains(key) and not j.at(key).is_null()) {
        value = j.at(key).get<T>();
    }
}

std::optional<std::chrono::seconds> seconds_from_json(const nlohmann::json& j, const char* key) {
    if (j.contains(key)) {
        return std::chrono::seconds(j.at(key).get<std::int64_t>());
    }
    return std::nullopt;
}

// a record without the hash keeps no usable token
std::optional<StoredIdToken> stored_id_token_from_json(const nlohmann::json& record) {
    if (not record.contains("id_token")) {
        return std::nullopt;
    }
    const auto& j = record.at("id_token");
    if (not j.is_object() or not j.contains("hash")) {
        return std::nullopt;
    }
    StoredIdToken token;
    token.hash = j.at("hash").get<std::string>();
    optional_from_json(j, "parent_hash", token.parent_hash);
    token.type = types::authorization::string_to_id_token_type(j.at("type").get<std::string>());
    token.authorization_type =
        types::authorization::string_to_authorization_type(j.at("authorization_type").get<std::string>());
    return token;
}

} // namespace

StoredIdToken to_stored_id_token(const types::authorization::ProvidedIdToken& token) {
    StoredIdToken stored;
    stored.hash = everest::helpers::id_token_match_hash(token.id_token.value);
    if (token.parent_id_token.has_value()) {
        stored.parent_hash = everest::helpers::id_token_match_hash(token.parent_id_token->value);
    }
    stored.type = token.id_token.type;
    stored.authorization_type = token.authorization_type;
    return stored;
}

types::authorization::ProvidedIdToken to_resumed_id_token(const StoredIdToken& token) {
    types::authorization::ProvidedIdToken resumed;
    resumed.id_token.type = token.type;
    resumed.authorization_type = token.authorization_type;
    return resumed;
}

types::evse_manager::TransactionResumed to_transaction_resumed(const StoredTransaction& transaction,
                                                               const types::powermeter::Powermeter& latest_meter_value,
                                                               bool paused_by_evse,
                                                               const InterruptedMeterTransaction& interrupted) {
    const auto stored_id_token = transaction.id_token.value_or(StoredIdToken{});
    types::evse_manager::TransactionResumed resumed;
    resumed.id_token_type = stored_id_token.type;
    resumed.authorization_type = stored_id_token.authorization_type;
    resumed.id_token_hash = stored_id_token.hash;
    resumed.parent_id_token_hash = stored_id_token.parent_hash;
    resumed.start_meter_value = transaction.start_meter_value.value_or(latest_meter_value);
    resumed.paused_by_evse = paused_by_evse;
    resumed.interrupted_signed_meter_value = interrupted.signed_meter_value;
    resumed.interrupted_start_signed_meter_value = interrupted.start_signed_meter_value;
    return resumed;
}

std::string resume_situation_to_string(ResumeSituation situation) {
    switch (situation) {
    case ResumeSituation::PowerLoss:
        return "PowerLoss";
    case ResumeSituation::Crash:
        return "Crash";
    case ResumeSituation::Restart:
        return "Restart";
    case ResumeSituation::Reboot:
        return "Reboot";
    case ResumeSituation::Unknown:
        return "Unknown";
    }
    return "Unknown";
}

std::optional<ResumeSituations> parse_resume_situations(const std::string& value) {
    std::vector<std::string> entries;
    std::stringstream stream(value);
    std::string entry;
    while (std::getline(stream, entry, ',')) {
        entries.push_back(trim(entry));
    }
    if (not value.empty() and value.back() == ',') {
        entries.emplace_back();
    }
    if (entries.empty()) {
        return std::nullopt;
    }

    if (entries.size() == 1 and entries.front() == NEVER) {
        return ResumeSituations{};
    }
    if (entries.size() == 1 and entries.front() == ALWAYS) {
        return ResumeSituations{ResumeSituation::PowerLoss, ResumeSituation::Crash, ResumeSituation::Restart,
                                ResumeSituation::Reboot, ResumeSituation::Unknown};
    }

    ResumeSituations situations;
    for (const auto& name : entries) {
        const auto situation = situation_from_string(name);
        if (not situation.has_value()) {
            return std::nullopt;
        }
        situations.insert(situation.value());
    }
    return situations;
}

types::powermeter::Powermeter trimmed_start_meter_value(const types::powermeter::Powermeter& meter_value) {
    types::powermeter::Powermeter trimmed;
    trimmed.timestamp = meter_value.timestamp;
    trimmed.energy_Wh_import = meter_value.energy_Wh_import;
    trimmed.energy_Wh_export = meter_value.energy_Wh_export;
    return trimmed;
}

void to_json(nlohmann::json& j, const StoredTransaction& t) {
    j = nlohmann::json{
        {"session_uuid", t.session_uuid},
        {"clean_shutdown", t.clean_shutdown},
    };
    if (t.resume_after_reset) {
        j["resume_after_reset"] = true;
        j["energy_transfer_paused"] = t.energy_transfer_paused;
    }
    if (t.paused_externally) {
        j["paused_externally"] = true;
    }
    if (t.stop_requested.has_value()) {
        j["stop_requested"] = types::evse_manager::stop_transaction_reason_to_string(t.stop_requested.value());
    }
    if (not t.allow_energy_transfer_resumption) {
        j["allow_energy_transfer_resumption"] = false;
    }
    if (not t.allow_resumption) {
        j["allow_resumption"] = false;
    }
    if (t.max_outage.has_value()) {
        j["max_outage_s"] = t.max_outage->count();
    }
    if (t.random_delay_range.has_value()) {
        j["random_delay_range_s"] = t.random_delay_range->count();
    }
    if (t.evcc_id_hash.has_value()) {
        j["evcc_id_hash"] = t.evcc_id_hash.value();
    }
    if (t.id_token.has_value()) {
        const auto& token = t.id_token.value();
        j["id_token"] = {
            {"hash", token.hash},
            {"type", types::authorization::id_token_type_to_string(token.type)},
            {"authorization_type", types::authorization::authorization_type_to_string(token.authorization_type)},
        };
        if (token.parent_hash.has_value()) {
            j["id_token"]["parent_hash"] = token.parent_hash.value();
        }
    }
    if (t.start_meter_value.has_value()) {
        j["start_meter_value"] = trimmed_start_meter_value(t.start_meter_value.value());
    }
    if (t.transaction_started_at.has_value()) {
        j["transaction_started_at"] = t.transaction_started_at.value();
    }
    if (t.last_alive.has_value()) {
        j["last_alive"] = t.last_alive.value();
    }
    if (t.boot_id.has_value()) {
        j["boot_id"] = t.boot_id.value();
    }
}

void from_json(const nlohmann::json& j, StoredTransaction& t) {
    t.session_uuid = j.at("session_uuid").get<std::string>();
    t.clean_shutdown = j.value("clean_shutdown", false);
    t.resume_after_reset = j.value("resume_after_reset", false);
    t.energy_transfer_paused = j.value("energy_transfer_paused", false);
    t.paused_externally = j.value("paused_externally", false);
    if (j.contains("stop_requested")) {
        t.stop_requested =
            types::evse_manager::string_to_stop_transaction_reason(j.at("stop_requested").get<std::string>());
    }
    t.allow_energy_transfer_resumption = j.value("allow_energy_transfer_resumption", true);
    t.allow_resumption = j.value("allow_resumption", true);
    t.max_outage = seconds_from_json(j, "max_outage_s");
    t.random_delay_range = seconds_from_json(j, "random_delay_range_s");
    optional_from_json(j, "evcc_id_hash", t.evcc_id_hash);
    t.id_token = stored_id_token_from_json(j);
    optional_from_json(j, "start_meter_value", t.start_meter_value);
    optional_from_json(j, "transaction_started_at", t.transaction_started_at);
    optional_from_json(j, "last_alive", t.last_alive);
    optional_from_json(j, "boot_id", t.boot_id);
}

void apply_resumption_policy(StoredTransaction& transaction, const ResumptionPolicy& policy) {
    transaction.allow_energy_transfer_resumption = policy.allow_energy_transfer;
    transaction.allow_resumption = policy.allow_resumption;
    if (policy.max_outage.count() > 0) {
        transaction.max_outage = policy.max_outage;
    } else {
        transaction.max_outage.reset();
    }
    if (policy.random_delay_range.count() > 0) {
        transaction.random_delay_range = policy.random_delay_range;
    } else {
        transaction.random_delay_range.reset();
    }
}

std::string evcc_id_match_hash(const std::string& evcc_id) {
    std::string value;
    std::copy_if(evcc_id.begin(), evcc_id.end(), std::back_inserter(value),
                 [](char c) { return c != ':' and c != '-'; });
    return everest::helpers::id_token_match_hash(value);
}

bool resume_requires_ev_identification(const StoredTransaction& transaction) {
    return transaction.evcc_id_hash.has_value();
}

bool resumes_paused(const StoredTransaction& transaction, bool ev_identified, bool resume_unidentified_ev) {
    if (not ev_identified and not resume_unidentified_ev) {
        return true;
    }
    if (transaction.resume_after_reset) {
        return transaction.energy_transfer_paused;
    }
    return not transaction.allow_energy_transfer_resumption;
}

std::chrono::seconds resume_random_delay_range(const StoredTransaction& transaction, bool ev_identified,
                                               bool resume_unidentified_ev) {
    if (transaction.resume_after_reset or resumes_paused(transaction, ev_identified, resume_unidentified_ev) or
        not transaction.random_delay_range.has_value() or transaction.random_delay_range->count() <= 0) {
        return std::chrono::seconds(0);
    }
    return transaction.random_delay_range.value();
}

ResumeSituation detect_resume_situation(const StoredTransaction& stored,
                                        const std::optional<std::string>& current_boot_id) {
    if (not stored.boot_id.has_value() or not current_boot_id.has_value()) {
        return ResumeSituation::Unknown;
    }
    const bool same_boot = stored.boot_id.value() == current_boot_id.value();
    if (same_boot) {
        return stored.clean_shutdown ? ResumeSituation::Restart : ResumeSituation::Crash;
    }
    return stored.clean_shutdown ? ResumeSituation::Reboot : ResumeSituation::PowerLoss;
}

ResumeDecision decide_resume(const StoredTransaction& stored, const std::optional<std::string>& current_boot_id,
                             const ResumeLimits& limits, std::chrono::time_point<date::utc_clock> now) {
    const auto situation = detect_resume_situation(stored, current_boot_id);
    const auto decision = [situation](bool resume, std::string reason) {
        return ResumeDecision{resume, std::move(reason), situation};
    };
    if (stored.stop_requested.has_value()) {
        return decision(false,
                        "a stop was requested with reason " +
                            types::evse_manager::stop_transaction_reason_to_string(stored.stop_requested.value()));
    }
    if (stored.resume_after_reset) {
        // OCPP 2.1 B13.FR.23: resumed even when the reset took longer than TxResumptionTimeout
        if (not stored.id_token.has_value()) {
            return decision(false, "the stored transaction has no id token");
        }
        return decision(true, "reset with resumption");
    }
    if (not limits.valid_configuration) {
        return decision(false, "resume_transaction_on_startup is invalid");
    }
    if (limits.situations.empty()) {
        return decision(false, "resume_transaction_on_startup is Never");
    }
    if (not stored.id_token.has_value()) {
        return decision(false, "the stored transaction has no id token");
    }
    if (not stored.allow_resumption) {
        return decision(false, "the resumption policy of the transaction does not allow resumption");
    }

    if (limits.situations.count(situation) == 0) {
        return decision(false, "situation " + resume_situation_to_string(situation) +
                                   " is not listed in resume_transaction_on_startup");
    }

    auto max_outage = limits.max_outage;
    if (stored.max_outage.has_value() and stored.max_outage->count() > 0 and
        (max_outage.count() == 0 or stored.max_outage.value() < max_outage)) {
        max_outage = stored.max_outage.value();
    }
    if (max_outage.count() > 0) {
        if (not stored.last_alive.has_value()) {
            return decision(false, "the outage duration is unknown");
        }
        const auto last_alive = Everest::Date::try_from_rfc3339(stored.last_alive.value());
        if (not last_alive.has_value()) {
            return decision(false, "the outage duration is unknown");
        }
        if (now < last_alive.value()) {
            return decision(false, "the system clock is before the last-alive time " + stored.last_alive.value() +
                                       "; without a real-time clock set resume_transaction_max_outage_s to 0");
        }
        const auto outage = std::chrono::duration_cast<std::chrono::seconds>(now - last_alive.value());
        if (outage > max_outage) {
            const std::string source = max_outage == limits.max_outage ? "resume_transaction_max_outage_s"
                                                                       : "the resumption policy of the transaction";
            return decision(false, "the outage of " + std::to_string(outage.count()) + " s exceeds " +
                                       std::to_string(max_outage.count()) + " s (" + source + ")");
        }
    }

    return decision(true, "situation " + resume_situation_to_string(situation));
}

types::evse_manager::StopTransactionReason stop_reason_after_restart(ResumeSituation situation) {
    switch (situation) {
    case ResumeSituation::Crash:
    case ResumeSituation::Restart:
    case ResumeSituation::Reboot:
        return types::evse_manager::StopTransactionReason::Reboot;
    case ResumeSituation::PowerLoss:
    case ResumeSituation::Unknown:
        return types::evse_manager::StopTransactionReason::PowerLoss;
    }
    return types::evse_manager::StopTransactionReason::PowerLoss;
}

std::optional<std::string> read_boot_id() {
    std::ifstream file("/proc/sys/kernel/random/boot_id");
    std::string boot_id;
    if (not std::getline(file, boot_id)) {
        return std::nullopt;
    }
    boot_id = trim(boot_id);
    if (boot_id.empty()) {
        return std::nullopt;
    }
    return boot_id;
}

} // namespace module
