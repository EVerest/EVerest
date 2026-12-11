// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "PowerFlow.hpp"

namespace module {

PowerFlow next_power_flow(const PowerFlowInputs& in) {
    if (!in.path)
        return PowerFlow::NoPath;
    if (!in.contactor_closed)
        return PowerFlow::AwaitingPower;
    if (in.drawing && in.current_a > 0)
        return PowerFlow::Charging;
    if (in.drawing && in.bpt && in.current_a < 0)
        return PowerFlow::Discharging;
    return PowerFlow::Held;
}

float flowing_current_a(PowerFlow state, const PowerFlowInputs& in) {
    return state == PowerFlow::Charging || state == PowerFlow::Discharging ? in.current_a : 0;
}

} // namespace module
