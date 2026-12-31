// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#ifndef OCPP_COMMON_UTILS_HPP
#define OCPP_COMMON_UTILS_HPP

#include <limits>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <vector>

namespace ocpp {

/// \brief Case insensitive compare for a case insensitive (Ci)String
bool iequals(const std::string& lhs, const std::string rhs);

/// \brief Case insensitive ordering for a case insensitive (Ci)String
bool iless(const std::string& lhs, const std::string& rhs);

bool is_integer(const std::string& value);
std::tuple<bool, int> is_positive_integer(const std::string& value);
bool is_decimal_number(const std::string& value);

bool is_rfc3339_datetime(const std::string& value);
bool is_boolean(const std::string& value);

bool is_equal(const float& value1, const float& value2, const double& epsilon = std::numeric_limits<double>::epsilon());
bool is_equal(const double& value1, const double& value2,
              const double& epsilon = std::numeric_limits<double>::epsilon());

/// \brief True if \p v is empty, or holds a value that is not NaN and not +/-Inf.
bool is_finite_or_unset(const std::optional<float>& v);

///
/// \brief Split string on a given character.
/// \param string_to_split  The string to split.
/// \param c                The character to split the string on.
/// \param trim             True if all strings must be trimmed as well. Defaults to 'false'.
/// \return A vector with the string 'segments'.
///
std::vector<std::string> split_string(const std::string& string_to_split, const char c, const bool trim = false);

///
/// \brief Trim string, removing leading and trailing white spaces.
/// \param string_to_trim   The string to trim.
/// \return The trimmed string.
///
std::string trim_string(const std::string& string_to_trim);

///
/// \brief Clamp the value to the maximum value of the given type
/// \param len The value to clamp
/// \return The clamped value
template <typename T, typename U> T constexpr clamp_to(U len) {
    using Common = std::common_type_t<T, U>;
    constexpr auto max = std::numeric_limits<T>::max();
    return (static_cast<Common>(len) <= static_cast<Common>(max)) ? static_cast<T>(len) : max;
}

std::size_t convert_to_positive_size_t(float value);

/// \brief Deepest JSON nesting accepted from the CSMS. OCPP messages nest far less deeply; the limit keeps a hostile
/// message from overflowing the stack in the recursive copy, dump and destruction paths of nlohmann::json.
constexpr std::size_t MAX_JSON_NESTING_DEPTH = 64;
} // namespace ocpp

#endif
