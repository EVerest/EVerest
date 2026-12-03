// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "V2GNegotiating.hpp"

#include "../FsmContext.hpp"
#include "AcBasic.hpp"
#include "Charging.hpp"
#include "Faulted.hpp"
#include "Stopping.hpp"

#include <everest/logging.hpp>

#include <chrono>

namespace module {

namespace api = API_types::ev_controller;

void V2GNegotiating::enter() {
    if (ctx.vars.selected())
        ctx.verify_inlet_lock(InletLock::Hook::Wake);
    if (ctx.vars.resume_awaiting_pwm) {
        ctx.arm_timer(std::chrono::seconds(60));
        ctx.set_cp(::types::ev_board_support::EvCpState::B);
        ctx.publish_e2m_state({api::State::V2GNegotiating, api::Substate::AwaitPwm});
        return;
    }
    if (!ctx.iso_start_charging()) {
        ctx.enqueue(Event{InternalFault{api::FaultType::Internal, std::string{"iso_start_charging rejected"}}});
    }
    ctx.publish_e2m_state({api::State::V2GNegotiating, m_phase});
}

void V2GNegotiating::publish_phase(api::Substate phase) {
    if (m_phase != phase) {
        m_phase = phase;
        ctx.publish_e2m_state({api::State::V2GNegotiating, phase});
    }
}

StateBase::Result V2GNegotiating::on_negotiation(const IsoNegotiationEvt& update) {
    if (const auto* phase = std::get_if<api::Substate>(&update.value)) {
        publish_phase(*phase);
    } else if (const auto* selected = std::get_if<api::Selected>(&update.value)) {
        if (m_phase != api::Substate::Selected) {
            ctx.select(*selected, update.ac_phases);
            publish_phase(api::Substate::Selected);
        }
    } else if (const auto* mismatch = std::get_if<api::MismatchReason>(&update.value)) {
        m_mismatch = *mismatch;
    } else {
        switch (std::get<IsoMilestone>(update.value)) {
        case IsoMilestone::SessionEstablished:
        case IsoMilestone::DcSessionEstablished:
        case IsoMilestone::SessionStopAcknowledged:
            return {false, nullptr};
        case IsoMilestone::VoltageRejected:
            if (ctx.vars.session)
                ctx.vars.session->ac_voltage_rejected = true;
            return {false, std::make_unique<Stopping>(ctx)};
        case IsoMilestone::PowerReady:
            ctx.vars.resume_awaiting_pwm = false;
            ctx.verify_inlet_lock(InletLock::Hook::BeforePower);
            return before_power();
        case IsoMilestone::PowerDeliveryStartSent:
            // [V2G2-846] [V2G2-847] [V2G20-1617] [V2G20-847]
            if (m_power_ready && ctx.inlet_lock.power_permitted() && ctx.vars.ac_transfer()) {
                if (ctx.vars.commanded_cp != ::types::ev_board_support::EvCpState::C)
                    ctx.set_cp(::types::ev_board_support::EvCpState::C);
                return {false, std::make_unique<Charging>(ctx, Charging::Entry::CpClosed)};
            }
            return {true, nullptr};
        }
    }
    return {false, nullptr};
}

StateBase::Result V2GNegotiating::before_power() {
    if (ctx.inlet_lock.state() == InletLock::State::LockFailed) {
        if (!ctx.vars.selected() && m_phase != api::Substate::SAP) {
            const bool iso20 = m_phase == api::Substate::Auth20 || m_phase == api::Substate::Discovery20 ||
                               m_phase == api::Substate::Detail20;
            if (const auto fault =
                    ctx.inlet_lock.wire_fault(iso20 ? InletLock::Wire::Iso20 : InletLock::Wire::LegacyDc))
                ctx.peer_actions.iso.set_connector_lock_fault(std::string(fault->code),
                                                              std::string(fault->explanation));
        }
        return stop_session(ctx);
    }
    m_waiting_lock = !ctx.inlet_lock.power_permitted();
    if (m_waiting_lock || !ctx.vars.selected())
        return {false, nullptr};
    m_power_ready = true;
    if (ctx.vars.ac_transfer()) {
        ctx.apply_battery_current();
        ctx.peer_actions.iso.permit_ac_start();
    } else {
        ctx.set_cp(::types::ev_board_support::EvCpState::C);
        ctx.allow_power_on(true);
    }
    return {false, nullptr};
}

StateBase::Result V2GNegotiating::on_event(EventType ev) {
    using EK = EventKind;
    switch (kind_of(ev)) {
    case EK::BspMeasurement: {
        const auto& m = std::get<BspMeasurementPayload>(ev.payload);
        ctx.vars.pwm_duty_cycle = m.cp_pwm_duty_cycle;
        if (ctx.vars.resume_awaiting_pwm && pwm_running(m.cp_pwm_duty_cycle)) {
            ctx.vars.resume_awaiting_pwm = false;
            ctx.publish_e2m_state({api::State::V2GNegotiating, api::Substate::SAP});
            ctx.cancel_timer();
            if (!ctx.iso_start_charging()) {
                ctx.vars.last_fault = api::FaultReport{api::FaultType::Internal,
                                                       std::string{"iso_start_charging rejected"}, std::nullopt};
                return {false, std::make_unique<Faulted>(ctx)};
            }
        }
        return {false, nullptr};
    }
    case EK::IsoNegotiation:
        return on_negotiation(std::get<IsoNegotiationEvt>(ev.payload));
    case EK::InletLockUpdate:
        if (m_waiting_lock || ctx.selection_lock_failed())
            return before_power();
        return {true, nullptr};
    case EK::IsoDcPowerOn:
        if (m_power_ready && ctx.inlet_lock.power_permitted() &&
            ctx.vars.commanded_cp == ::types::ev_board_support::EvCpState::C)
            return {false, std::make_unique<Charging>(ctx, Charging::Entry::CpClosed)};
        return {true, nullptr};
    case EK::IsoStopFromCharger:
        ctx.vars.charger_stopped = true;
        return {false, std::make_unique<Stopping>(ctx)};
    case EK::IsoV2GFinished:
        if (ctx.vars.resume_awaiting_pwm) {
            return {true, nullptr};
        }
        if (m_mismatch)
            return basic_ac_or_mismatch(ctx, *m_mismatch);
        EVLOG_warning << "EvController: V2G session ended during negotiation";
        ctx.publish_e2m_fault(api::FaultReport{api::FaultType::V2GTimeout,
                                               std::string{"V2G session ended during negotiation"}, std::nullopt});
        return finish_stopping(ctx);
    case EK::StateDeadline:
        if (!ctx.vars.resume_awaiting_pwm) {
            return {true, nullptr};
        }
        ctx.vars.last_fault =
            api::FaultReport{api::FaultType::V2GTimeout, std::string{"no PWM to resume the session"}, std::nullopt};
        return {false, std::make_unique<Faulted>(ctx)};
    case EK::BspEvent:
        return handle_pilot_event(ev);
    case EK::InternalFault:
        return transition_to_fault(ctx, std::get<InternalFault>(ev.payload));
    case EK::Disable:
        return transition_to_disabled(ctx);
    case EK::QueryState:
        return handle_query_state(
            ctx, {api::State::V2GNegotiating, ctx.vars.resume_awaiting_pwm ? api::Substate::AwaitPwm : m_phase});
    case EK::StopSession:
        return stop_session(ctx);
    case EK::PauseSession:
    case EK::ResumeSession:
    case EK::SetChargingCurrent:
    case EK::BcbToggle:
        return reject(ev, "negotiation in progress");
    case EK::Enable:
    case EK::IsoDerNegotiated:
    case EK::IsoDerControl:
    case EK::IsoWeldingDetectionFailed:
    case EK::EvInfo:
    case EK::SlacState:
    case EK::DcEvseLimits:
    case EK::DcEvsePresentCurrent:
    case EK::DcInletVoltage:
    case EK::DcEvsePresentVoltage:
    case EK::IsoPowerDeliveryStopped:
    case EK::IsoAcMaxCurrent:
    case EK::IsoAcTargetPower:
    case EK::IsoPauseFromCharger:
    case EK::SetBehaviors:
    case EK::ResetCar:
    case EK::ForceUnlock:
    case EK::PatchCar:
    case EK::BeginSession:
    case EK::SetPresentValues:
    case EK::RaiseError:
    case EK::ClearError:
    case EK::Shutdown:
        return {true, nullptr};
    }
    return {true, nullptr};
}

} // namespace module
