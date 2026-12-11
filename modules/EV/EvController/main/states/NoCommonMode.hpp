// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include "../FsmContext.hpp"

namespace module {
class NoCommonMode final : public StateBase {
public:
    NoCommonMode(FsmContext& ctx, API_types::ev_controller::MismatchReason reason) : StateBase(ctx), m_reason(reason) {
    }
    StateId get_id() const override {
        return StateId::NoCommonMode;
    }
    void enter() override {
        const bool ac = ctx.release_as_ac();
        ctx.allow_power_on(false);
        ctx.set_cp(::types::ev_board_support::EvCpState::B);
        ctx.publish_no_common_mode(m_reason);
        ctx.publish_e2m_state({API_types::ev_controller::State::NoCommonMode, {}});
        ctx.release_inlet(ac);
    }

protected:
    Result on_event(EventType ev) override {
        switch (kind_of(ev)) {
        case EventKind::InletLockUpdate:
        case EventKind::IsoNegotiation:
        case EventKind::DcInletVoltage:
        case EventKind::SetPresentValues:
            ctx.release_inlet(ctx.release_as_ac());
            return {false, nullptr};
        case EventKind::StopSession:
            ctx.release_inlet(ctx.release_as_ac(), true);
            return {false, nullptr};
        case EventKind::BspEvent:
            if (std::get<BspEventPayload>(ev.payload).bsp_event.event == types::board_support_common::Event::PowerOff)
                ctx.release_inlet(ctx.release_as_ac());
            return handle_pilot_event(ev);
        case EventKind::Disable:
            return transition_to_disabled(ctx);
        case EventKind::InternalFault:
            return transition_to_fault(ctx, std::get<InternalFault>(ev.payload));
        case EventKind::QueryState:
            return handle_query_state(ctx, {API_types::ev_controller::State::NoCommonMode, {}});
        default:
            return {true, nullptr};
        }
    }

private:
    API_types::ev_controller::MismatchReason m_reason;
};
} // namespace module
