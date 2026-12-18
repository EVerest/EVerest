// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "Plugged.hpp"

#include "../BehaviorRegistry.hpp"
#include "../FsmContext.hpp"
#include "AcBasic.hpp"
#include "NoCommonMode.hpp"
#include "SlacMatching.hpp"

#include <chrono>
#include <optional>
#include <variant>

namespace module {

namespace api = API_types::ev_controller;

void Plugged::enter() {
    const bool fresh = !ctx.active_car;
    ctx.activate_car();
    if (fresh)
        ctx.verify_inlet_lock(InletLock::Hook::Plug);
    else if (m_restart != ChargerRestart::None)
        ctx.verify_inlet_lock(InletLock::Hook::Wake);
    ++ctx.vars.plug_generation;
    // Queue BeginSession before changing CP so it precedes any peer response.
    ctx.enqueue(Event{BeginSessionEvt{ctx.vars.plug_generation}});
    ctx.set_cp(::types::ev_board_support::EvCpState::B);
    ctx.allow_power_on(false);
    // A hard teardown can end the previous session without IsoV2GFinished.
    ctx.vars.iso_session_active = false;
    if (m_restart == ChargerRestart::Settle) {
        ctx.arm_timer(kChargerWakeSettle);
    }
    ctx.publish_e2m_state({api::State::Plugged, std::nullopt});
}

void Plugged::prepare_session() {
    const auto& car = ctx.car();
    if (!ctx.vars.session) {
        ctx.vars.session.emplace();
        ctx.vars.session->pending_curve = car.session.curve;
        if (offers_ac(car))
            ctx.set_desired_ac_params(car.ac.charging_current_a.value_or(car.ac.max_current_a), car.ac.phases == 3);
    }
}

StateBase::Result Plugged::select_on_pilot() {
    const auto duty = ctx.vars.pwm_duty_cycle;
    const bool nominal = pwm_nominal(duty);
    const bool five_percent = pwm_five_percent(duty);
    prepare_session();
    const auto& car = ctx.car();
    if (ctx.vars.basic_ac()) {
        if (nominal)
            return {false, std::make_unique<AcBasic>(ctx)};
        return {true, nullptr};
    }
    m_awaiting_hlc_offer = false;
    bool dc_hlc = false;
    for (auto protocol : car.protocols) {
        if (protocol == api::CarProtocol::IEC61851) {
            if (basic_ac_available(ctx))
                return {false, std::make_unique<AcBasic>(ctx)};
            continue;
        }
        for (auto service : car.services) {
            if (!compatible(protocol, service, car.inlet))
                continue;
            if (five_percent)
                return begin_matching(ctx);
            if (compatible(protocol, service, api::CarInlet::AC)) {
                if (sample_behavior<BehaviorHook::AcHlcStart>(ctx.behaviors()) == api::AcHlcTrigger::NominalOrFallback)
                    return begin_matching(ctx);
                m_awaiting_hlc_offer = true;
            } else {
                dc_hlc = true;
            }
        }
    }
    if (dc_hlc && !m_awaiting_hlc_offer && nominal && !m_iso_pwm_waiting) {
        m_iso_pwm_waiting = true;
        ctx.arm_timer(std::chrono::seconds(10));
    }
    return {false, nullptr};
}

StateBase::Result Plugged::on_event(EventType ev) {
    using EK = EventKind;
    switch (kind_of(ev)) {
    case EK::BeginSession: {
        if (std::get<BeginSessionEvt>(ev.payload).plug_generation != ctx.vars.plug_generation) {
            return {true, nullptr};
        }
        prepare_session();
        return {false, nullptr};
    }
    case EK::StateDeadline:
        if (m_restart == ChargerRestart::Settle) {
            m_restart = ChargerRestart::AwaitPwm;
            if (pwm_running(ctx.vars.pwm_duty_cycle)) {
                m_restart = ChargerRestart::None;
                return select_on_pilot();
            }
            return {false, nullptr};
        }
        if (!m_iso_pwm_waiting) {
            return {true, nullptr};
        }
        m_iso_pwm_waiting = false;
        return {false, std::make_unique<NoCommonMode>(ctx, api::MismatchReason::NoHlcOffer)};
    case EK::BspMeasurement: {
        const auto& m = std::get<BspMeasurementPayload>(ev.payload);
        ctx.vars.pwm_duty_cycle = m.cp_pwm_duty_cycle;
        if (m_restart == ChargerRestart::Settle ||
            (m_restart == ChargerRestart::AwaitPwm && !pwm_running(m.cp_pwm_duty_cycle)))
            return {false, nullptr};
        m_restart = ChargerRestart::None;
        return select_on_pilot();
    }
    case EK::BspEvent:
        if (m_awaiting_hlc_offer && std::get<BspEventPayload>(ev.payload).bsp_event.event ==
                                        ::types::board_support_common::Event::Disconnected) {
            ctx.publish_no_common_mode(api::MismatchReason::NoHlcOffer);
        }
        return handle_pilot_event(ev);
    case EK::InternalFault:
        return transition_to_fault(ctx, std::get<InternalFault>(ev.payload));
    case EK::Disable:
        return transition_to_disabled(ctx);
    case EK::QueryState:
        return handle_query_state(ctx, {api::State::Plugged, std::nullopt});
    case EK::StopSession:
        if (m_awaiting_hlc_offer)
            return {false, std::make_unique<NoCommonMode>(ctx, api::MismatchReason::NoHlcOffer)};
        return stop_session(ctx);
    case EK::PauseSession:
    case EK::ResumeSession:
    case EK::SetChargingCurrent:
    case EK::BcbToggle:
        return reject(ev, "no session active");
    case EK::InletLockUpdate:
        if (ctx.selection_lock_failed()) {
            return stop_session(ctx);
        }
        return {true, nullptr};
    case EK::SetPresentValues:
    case EK::EvInfo:
    case EK::DcInletVoltage:
    case EK::DcEvsePresentVoltage:
    case EK::Enable:
    case EK::IsoDerNegotiated:
    case EK::IsoDerControl:
    case EK::IsoWeldingDetectionFailed:
    case EK::SlacState:
    case EK::DcEvseLimits:
    case EK::DcEvsePresentCurrent:
    case EK::IsoPowerDeliveryStopped:
    case EK::IsoNegotiation:
    case EK::IsoAcMaxCurrent:
    case EK::IsoAcTargetPower:
    case EK::IsoStopFromCharger:
    case EK::IsoV2GFinished:
    case EK::IsoDcPowerOn:
    case EK::IsoPauseFromCharger:
    case EK::SetBehaviors:
    case EK::ResetCar:
    case EK::ForceUnlock:
    case EK::PatchCar:
    case EK::RaiseError:
    case EK::ClearError:
    case EK::Shutdown:
        return {true, nullptr};
    }
    return {true, nullptr};
}

} // namespace module
