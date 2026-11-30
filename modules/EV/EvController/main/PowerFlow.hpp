// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <everest_api_types/ev_controller/API.hpp>

namespace module {

using PowerFlow = everest::lib::API::V1_0::types::ev_controller::PowerFlow;

struct PowerFlowInputs {
    bool path{false};
    bool contactor_closed{false};
    bool drawing{false};
    bool bpt{false};
    float current_a{0};
};

PowerFlow next_power_flow(const PowerFlowInputs& in);
float flowing_current_a(PowerFlow state, const PowerFlowInputs& in);

} // namespace module
