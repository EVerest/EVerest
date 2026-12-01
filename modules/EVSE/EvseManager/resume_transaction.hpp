// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <optional>
#include <string>

#include <nlohmann/json.hpp>

#include <generated/types/authorization.hpp>
#include <generated/types/powermeter.hpp>

namespace module {

/// \brief Id token of a stored transaction. Only hashes of the token values are kept.
struct StoredIdToken {
    /// everest::helpers::id_token_match_hash() of the token value
    std::string hash;
    std::optional<std::string> parent_hash;
    types::authorization::IdTokenType type{types::authorization::IdTokenType::Local};
    types::authorization::AuthorizationType authorization_type{types::authorization::AuthorizationType::RFID};
};

StoredIdToken to_stored_id_token(const types::authorization::ProvidedIdToken& token);

/// \brief Transaction record kept in persistent storage while a transaction is active
struct StoredTransaction {
    std::string session_uuid;
    std::optional<StoredIdToken> id_token;
    std::optional<types::powermeter::Powermeter> start_meter_value;
    std::optional<std::string> transaction_started_at;
    std::optional<std::string> last_alive;
};

void to_json(nlohmann::json& j, const StoredTransaction& t);
void from_json(const nlohmann::json& j, StoredTransaction& t);

} // namespace module
