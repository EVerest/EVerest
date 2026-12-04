// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "StateBase.hpp"

#include "FsmContext.hpp"
#include "states/ChargerFault.hpp"
#include "states/Stopping.hpp"
#include "states/Unplugged.hpp"

#include <generated/types/board_support_common.hpp>

#include <optional>
#include <string>
#include <utility>

namespace module {

namespace {
// IEC 61851-1 Table A.8: any PWM (3 % to 97 %) is a running oscillator; 0 % or 100 % is off.
bool oscillating(float duty_pct) {
    return duty_pct >= 3.0f && duty_pct <= 97.0f;
}
// A CP-signalled DC transfer. MCS holds C without an oscillator, as in its wake pulse.
bool dc_at_c_or_d(const SimVars& vars) {
    using Cp = ::types::ev_board_support::EvCpState;
    return vars.selected() && !vars.ac_transfer() && !vars.mcs_transfer() &&
           (vars.commanded_cp == Cp::C || vars.commanded_cp == Cp::D);
}
// BcbToggling drives C against an oscillator that is off by design.
bool oscillator_lost(StateId state, const Event& ev) {
    const auto* m = std::get_if<BspMeasurementPayload>(&ev.payload);
    return m && state != StateId::BcbToggling && !oscillating(m->cp_pwm_duty_cycle);
}
} // namespace

StateBase::Result StateBase::feed(EventType ev) {
    if (get_id() != StateId::Disabled && get_id() != StateId::Faulted) {
        if (const auto* fault = std::get_if<InternalFault>(&ev.payload))
            return transition_to_fault(ctx, *fault);
    }
    const bool lock_failed =
        std::holds_alternative<InletLockUpdate>(ev.payload) && ctx.inlet_lock.state() == InletLock::State::LockFailed;
    const bool oscillator_off = oscillator_lost(get_id(), ev);
    // Emergency shutdown: a DC EV at C or D changes to B and withdraws power when its inlet lock fails, or on the
    // first measurement that shows the oscillator off (IEC 61851-23 Table CC.14 t502-t504: 50 ms).
    const bool emergency = (lock_failed || oscillator_off) && dc_at_c_or_d(ctx.vars);
    if (emergency) {
        ctx.set_cp(::types::ev_board_support::EvCpState::B);
        ctx.allow_power_on(false);
    }
    // The wire fault reaches the ISO stack before the emergency or a handler stops the session.
    ctx.publish_inlet_lock();
    if (emergency) {
        ctx.peer_actions.iso.emergency_shutdown();
    }
    if (emergency && oscillator_off) {
        if (get_id() == StateId::Stopping)
            return {false, nullptr};
        ctx.vars.charger_stopped = true;
        return ctx.vars.iso_session_active ? Result{false, std::make_unique<Stopping>(ctx)} : finish_stopping(ctx);
    }
    if (lock_failed && (get_id() == StateId::Charging || get_id() == StateId::ChargingPwmPaused ||
                        get_id() == StateId::Paused || get_id() == StateId::BcbToggling)) {
        ctx.vars.charger_stopped = false;
        return ctx.vars.iso_session_active ? Result{false, std::make_unique<Stopping>(ctx)} : finish_stopping(ctx);
    }
    std::optional<bool> presence;
    if (const auto* p = std::get_if<BspEventPayload>(&ev.payload)) {
        using Pilot = ::types::board_support_common::Event;
        switch (p->bsp_event.event) {
        case Pilot::A:
        case Pilot::B:
            presence = true;
            break;
        case Pilot::C:
        case Pilot::D:
            ctx.vars.awaiting_ac_power_off = true;
            presence = true;
            break;
        case Pilot::Disconnected:
            ctx.vars.awaiting_ac_power_off = false;
            if (ctx.pilot_present) {
                ctx.inlet_lock.disconnected();
            }
            presence = false;
            break;
        // F is the charger signaling a fault; E is a pilot at 0 V, the charger
        // off or the pilot shorted. Neither says whether the EV is plugged, so
        // presence stays as it was.
        case Pilot::E:
        case Pilot::F:
            break;
        case Pilot::PowerOn:
            ctx.vars.board_power_on = true;
            ctx.vars.awaiting_ac_power_off = true;
            ctx.vars.inlet_voltage.reset();
            break;
        case Pilot::PowerOff:
            if (ev.observed_at.since_boot >= ctx.vars.power_withdrawn_at.since_boot) {
                if (ctx.vars.board_power_on)
                    ctx.mark_power_withdrawn(ev.observed_at);
                ctx.vars.board_power_on = false;
                if (!ctx.vars.power_allowed)
                    ctx.vars.awaiting_ac_power_off = false;
            }
            break;
        }
    }
    // The handler sees the previous presence for edge detection; the next
    // state's enter sees the updated presence, including on disconnect.
    auto result = on_event(std::move(ev));
    if (presence) {
        ctx.pilot_present = *presence;
        if (!*presence)
            ctx.unplug_car();
    }
    return result;
}

void StateBase::leave() {
    on_leave();
    ctx.cancel_timer();
}

StateBase::Result StateBase::reject(const Event& ev, std::string_view reason) {
    ctx.publish_e2m_command_ack(std::string{command_verb(kind_of(ev))}, std::string{reason});
    return {false, nullptr};
}

StateBase::Result StateBase::handle_pilot_event(const Event& ev) {
    const auto& p = std::get<BspEventPayload>(ev.payload);
    if (::types::board_support_common::event_to_string(p.bsp_event.event) == "Disconnected") {
        return {false, std::make_unique<Unplugged>(ctx)};
    }
    if (is_charger_fault(p.bsp_event.event)) {
        return handle_charger_fault(p.bsp_event.event);
    }
    return {true, nullptr};
}

bool StateBase::is_charger_fault(::types::board_support_common::Event pilot) {
    return pilot == ::types::board_support_common::Event::E || pilot == ::types::board_support_common::Event::F;
}

StateBase::Result StateBase::handle_charger_fault(::types::board_support_common::Event pilot) {
    ctx.iso_abort_charging();
    if (!ctx.vars.power_allowed && ctx.vars.dc_sessions_on_plug.established())
        ctx.mark_power_withdrawn();
    ctx.allow_power_on(false);
    ctx.set_cp(::types::ev_board_support::EvCpState::B);
    ctx.slac_reset();
    ctx.publish_e2m_fault(API_types::ev_controller::FaultReport{
        API_types::ev_controller::FaultType::ChargerFault,
        "pilot " + ::types::board_support_common::event_to_string(pilot), std::nullopt});
    return {false, std::make_unique<ChargerFault>(ctx)};
}

} // namespace module
