// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#ifndef everest_helpers_HPP
#define everest_helpers_HPP

#include <algorithm>
#include <cctype>
#include <string>

namespace types::authorization {
struct ProvidedIdToken;
struct IdToken;
} // namespace types::authorization

namespace everest::helpers {

/// \brief Redacts a provided \p token by hashing it
/// \returns a hashed version of the provided token
std::string redact(const std::string& token);

types::authorization::ProvidedIdToken redact(const types::authorization::ProvidedIdToken& token);

/// \brief Escapes various HTML characters
/// \returns an escaped version of the provided html
std::string escape_html(const std::string& html);

/// \brief Compares two strings case-insensitively
/// \returns true if the strings are equal, false otherwise
bool is_equal_case_insensitive(const std::string& str1, const std::string& str2);

/// \brief Compares two IdTokens case-insensitively
/// \returns true if the IdTokens are equal, false otherwise
/// \note This function compares the value and type of the IdTokens
bool is_equal_case_insensitive(const types::authorization::IdToken& token1,
                               const types::authorization::IdToken& token2);

/// \brief Compares two ProvidedIdTokens case-insensitively
/// \returns true if the ProvidedIdTokens are equal, false otherwise
/// \note This function compares the id_token and type of the ProvidedIdTokens
bool is_equal_case_insensitive(const types::authorization::ProvidedIdToken& token1,
                               const types::authorization::ProvidedIdToken& token2);

/// \brief Hash of an id token value that matches when is_equal_case_insensitive() does
/// \returns SHA-256 of the lower-case value as lower-case hex, empty if it cannot be calculated
std::string id_token_match_hash(const std::string& value);

/// \brief Provide a UUID
/// \returns a UUID string. This UUID is 36 characters long
std::string get_uuid();

/// \brief Provide a base64 encoded UUID
/// \returns a base64 encoded UUID string. This UUID is 22 characters long
std::string get_base64_uuid();

/// \brief Provide a base64 encoded ID
/// \returns a base64 encoded ID string. This ID is 16 characters long
std::string get_base64_id();

} // namespace everest::helpers

#endif
