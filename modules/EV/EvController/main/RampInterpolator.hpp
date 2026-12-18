// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <chrono>

namespace module {

class FsmContext;

// Advance the linear current ramp before integrating SoC for this tick. Clear it at the endpoint.
void ramp_step(FsmContext& ctx, std::chrono::steady_clock::time_point now);

} // namespace module
