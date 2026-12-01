// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "resume_transaction.hpp"

#include <fstream>

#include <everest/helpers/helpers.hpp>

namespace module {

namespace {

std::string trim(const std::string& value) {
    const auto first = value.find_first_not_of(" \t");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = value.find_last_not_of(" \t");
    return value.substr(first, last - first + 1);
}

template <typename T> void optional_from_json(const nlohmann::json& j, const char* key, std::optional<T>& value) {
    if (j.contains(key) and not j.at(key).is_null()) {
        value = j.at(key).get<T>();
    }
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

void to_json(nlohmann::json& j, const StoredTransaction& t) {
    j = nlohmann::json{
        {"session_uuid", t.session_uuid},
        {"clean_shutdown", t.clean_shutdown},
    };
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
        j["start_meter_value"] = t.start_meter_value.value();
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
    t.id_token = stored_id_token_from_json(j);
    optional_from_json(j, "start_meter_value", t.start_meter_value);
    optional_from_json(j, "transaction_started_at", t.transaction_started_at);
    optional_from_json(j, "last_alive", t.last_alive);
    optional_from_json(j, "boot_id", t.boot_id);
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
