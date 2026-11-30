// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <everest_api_types/evse_board_support/API.hpp>
#include <optional>
#include <stdint.h>
#include <string>

namespace everest::lib::API::V1_0::types::ev_board_support {

enum class EvCpState {
    A,
    B,
    C,
    D,
    E,
};

struct BspMeasurement {
    evse_board_support::ProximityPilot proximity_pilot;
    float cp_pwm_duty_cycle;
    std::optional<float> rcd_current_mA;
};

enum class InletCircuit {
    DC,
    AC,
};

struct InletVoltage {
    float voltage_V;
    std::string timestamp;
    InletCircuit circuit;
};

} // namespace everest::lib::API::V1_0::types::ev_board_support
