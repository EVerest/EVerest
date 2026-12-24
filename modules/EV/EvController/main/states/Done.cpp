// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "Done.hpp"
#include "../FsmContext.hpp"

namespace module {

void Done::enter() {
    ctx.allow_power_on(false);
    ctx.set_cp(types::ev_board_support::EvCpState::B);
    ctx.release_inlet(m_ac);
    ctx.publish_e2m_state({API_types::ev_controller::State::Done, {}});
}

StateBase::Result Done::on_event(EventType ev) {
    switch (kind_of(ev)) {
    case EventKind::BspEvent:
        if (std::get<BspEventPayload>(ev.payload).bsp_event.event == types::board_support_common::Event::PowerOff)
            ctx.release_inlet(m_ac);
        return handle_pilot_event(ev);
    case EventKind::Disable:
        return transition_to_disabled(ctx, m_ac);
    case EventKind::InternalFault:
        return transition_to_fault(ctx, std::get<InternalFault>(ev.payload));
    case EventKind::QueryState:
        return handle_query_state(ctx, {API_types::ev_controller::State::Done, {}});
    case EventKind::InletLockUpdate:
    case EventKind::IsoNegotiation:
    case EventKind::IsoV2GFinished:
    case EventKind::DcInletVoltage:
    case EventKind::SetPresentValues:
        ctx.release_inlet(m_ac);
        return {false, nullptr};
    case EventKind::StopSession:
        ctx.release_inlet(m_ac, true);
        return {false, nullptr};
    default:
        if (!command_verb(kind_of(ev)).empty())
            return reject(ev, "session complete");
        return {true, nullptr};
    }
}

} // namespace module
