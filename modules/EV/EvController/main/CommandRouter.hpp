// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include "../EvController.hpp"
#include "EvCtlRuntime.hpp"

#include <framework/everest.hpp>

#include <vector>

namespace module {

// Subscribe to EvController commands. Invoke the returned tokens before destroying the runtime.
std::vector<Everest::UnsubscribeToken> setup_command_router(EvCtlRuntime& rt, EvController& mod);

} // namespace module
