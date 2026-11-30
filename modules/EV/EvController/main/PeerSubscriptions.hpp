// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include "../EvController.hpp"
#include "EvCtlRuntime.hpp"

namespace module {

// Enqueues BSP and SLAC peer variables for the runtime to consume and republish.
void setup_peer_subscriptions(EvCtlRuntime& rt, EvController& mod);

// The release input an inlet reading becomes, if any.
std::optional<Event> inlet_voltage_event(const ::types::ev_board_support::InletVoltage& sample);

} // namespace module
