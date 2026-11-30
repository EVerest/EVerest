// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "AcBasic.hpp"
#include "../FsmContext.hpp"
#include "Charging.hpp"
#include "NoCommonMode.hpp"
#include "Plugged.hpp"

#include <chrono>

namespace module {
namespace api = API_types::ev_controller;

bool basic_ac_available(const FsmContext& ctx) {
    return pwm_nominal(ctx.vars.pwm_duty_cycle) && offers(ctx.car(), api::CarProtocol::IEC61851);
}

StateBase::Result basic_ac_or_mismatch(FsmContext& ctx, api::MismatchReason reason) {
    if (basic_ac_available(ctx))
        return {false, std::make_unique<AcBasic>(ctx)};
    return {false, std::make_unique<NoCommonMode>(ctx, reason)};
}

void AcBasic::enter() {
    ctx.select({api::CarProtocol::IEC61851, api::CarService::AC, {}});
    ctx.verify_inlet_lock(InletLock::Hook::BeforePower);
    ctx.publish_e2m_state({api::State::AcBasic, {}});
    if (ctx.inlet_lock.power_permitted())
        ctx.arm_timer(std::chrono::milliseconds{1});
}

StateBase::Result AcBasic::on_event(EventType ev) {
    switch (kind_of(ev)) {
    case EventKind::BspMeasurement:
        ctx.vars.pwm_duty_cycle = std::get<BspMeasurementPayload>(ev.payload).cp_pwm_duty_cycle;
        [[fallthrough]];
    case EventKind::StateDeadline:
    case EventKind::InletLockUpdate:
        if (!pwm_nominal(ctx.vars.pwm_duty_cycle))
            return {false, std::make_unique<Plugged>(ctx)};
        if (ctx.inlet_lock.power_permitted())
            return {false, std::make_unique<Charging>(ctx)};
        if (ctx.inlet_lock.state() == InletLock::State::LockFailed) {
            return stop_session(ctx);
        }
        return {false, nullptr};
    case EventKind::BspEvent:
        return handle_pilot_event(ev);
    case EventKind::StopSession:
        return stop_session(ctx);
    case EventKind::QueryState:
        return handle_query_state(ctx, {api::State::AcBasic, {}});
    case EventKind::Disable:
        return transition_to_disabled(ctx);
    case EventKind::InternalFault:
        return transition_to_fault(ctx, std::get<InternalFault>(ev.payload));
    default:
        return {true, nullptr};
    }
}
} // namespace module
