// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "utilities/date_time.hpp"

#include <stdexcept>

#include <everest/date/date.hpp>

namespace everest::lib::API {

static everest::lib::datetime::utc_time_point parse_date_time(const std::string& value) {
    const auto time_point = everest::lib::datetime::parse_rfc3339(value);
    if (not time_point.has_value()) {
        throw std::invalid_argument("not a date-time: " + value);
    }
    return *time_point;
}

std::string date_time_from_json(const nlohmann::json& j) {
    return everest::lib::datetime::to_rfc3339(parse_date_time(j.get<std::string>()));
}

std::string acquisition_time_from_json(const nlohmann::json& j) {
    auto value = j.get<std::string>();
    parse_date_time(value);
    return value;
}

} // namespace everest::lib::API
