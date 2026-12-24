// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <iso15118/ev/d2/context.hpp>
#include <iso15118/ev/d2/states.hpp>

namespace iso15118::ev::d2::state {

// Polls ChargeParameterDiscoveryReq until EVSEProcessing=Finished, then branches DC -> CableCheck,
// AC -> PowerDelivery(Start).
struct ChargeParameterDiscovery : public StateBase {
    ChargeParameterDiscovery(Context& ctx, bool waiting_power = false) :
        StateBase(ctx, StateID::ChargeParameterDiscovery), m_waiting_power(waiting_power) {
    }

    void enter() final;
    Result feed(Event) final;

private:
    bool m_waiting_power;
};

// Sends the ChargeParameterDiscoveryReq for the session's energy transfer mode and creates the state
// awaiting it.
BasePointerType to_charge_parameter_discovery(Context& ctx);

} // namespace iso15118::ev::d2::state
