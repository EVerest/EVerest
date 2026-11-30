// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <everest_api_types/ev_board_support/API.hpp>
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wignored-qualifiers"
#pragma GCC diagnostic ignored "-Wunused-function"
#include "generated/types/board_support_common.hpp"
#include "generated/types/ev_board_support.hpp"
#pragma GCC diagnostic pop

namespace everest::lib::API::V1_0::types::ev_board_support {

using EvCpState_Internal = ::types::ev_board_support::EvCpState;
using EvCpState_External = EvCpState;

EvCpState_Internal to_internal_api(EvCpState_External const& val);
EvCpState_External to_external_api(EvCpState_Internal const& val);

using BspMeasurement_Internal = ::types::board_support_common::BspMeasurement;
using BspMeasurement_External = BspMeasurement;

BspMeasurement_Internal to_internal_api(BspMeasurement_External const& val);
BspMeasurement_External to_external_api(BspMeasurement_Internal const& val);

using InletCircuit_Internal = ::types::ev_board_support::InletCircuit;
using InletCircuit_External = InletCircuit;

InletCircuit_Internal to_internal_api(InletCircuit_External const& val);

::types::ev_board_support::InletVoltage to_internal_api(InletVoltage const& sample);

} // namespace everest::lib::API::V1_0::types::ev_board_support
