// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "SlacMatching.hpp"

#include "../BehaviorRegistry.hpp"
#include "../FsmContext.hpp"
#include "AcBasic.hpp"
#include "V2GNegotiating.hpp"

#include <algorithm>
#include <chrono>
#include <utility>

namespace module {

namespace api = API_types::ev_controller;
namespace {
constexpr auto kMcsWakePulse = std::chrono::seconds{4};

void refresh_hlc_offer(FsmContext& ctx) {
    auto& offer = ctx.vars.session->hlc_offer.emplace(ctx.car());
    if (!pwm_five_percent(ctx.vars.pwm_duty_cycle)) {
        const auto dc_service = [](auto service) {
            return !compatible(api::CarProtocol::ISO15118_20, service, api::CarInlet::AC);
        };
        offer.services.erase(std::remove_if(offer.services.begin(), offer.services.end(), dc_service),
                             offer.services.end());
    }
    if (basic_ac_available(ctx)) {
        const auto basic = std::find(offer.protocols.begin(), offer.protocols.end(), api::CarProtocol::IEC61851);
        offer.protocols.erase(basic, offer.protocols.end());
    }
}
} // namespace

StateBase::Result begin_matching(FsmContext& ctx) {
    refresh_hlc_offer(ctx);
    const std::chrono::seconds deadline{sample_behavior<BehaviorHook::SlacStart>(ctx.behaviors())};
    if (deadline.count() == 0)
        return basic_ac_or_mismatch(ctx, api::MismatchReason::SlacFailed);
    return {false, std::make_unique<SlacMatching>(ctx, deadline)};
}

SlacMatching::SlacMatching(FsmContext& ctx) :
    SlacMatching(ctx, std::chrono::seconds(sample_behavior<BehaviorHook::SlacStart>(ctx.behaviors()))) {
}

void SlacMatching::enter() {
    ctx.publish_e2m_state({api::State::SlacMatching, {}});
    if (m_deadline.count() == 0) {
        m_failed = true;
        ctx.enqueue(Event{SlacStatePayload{"UNMATCHED"}});
    } else if (ctx.car().inlet == api::CarInlet::MCS) {
        ctx.verify_inlet_lock(InletLock::Hook::BeforePower);
        m_waiting_lock = !ctx.inlet_lock.power_permitted();
        if (!m_waiting_lock) {
            // IEC 61851-23-3 CC.5.2.4
            m_wake_pulse = true;
            ctx.set_cp(::types::ev_board_support::EvCpState::C);
            ctx.arm_timer(kMcsWakePulse);
        }
    } else {
        start_matching();
        ctx.arm_timer(m_deadline);
    }
}

void SlacMatching::start_matching() {
    m_matching_seen = false;
    if (!ctx.slac_trigger_matching()) {
        m_failed = true;
        ctx.enqueue(Event{SlacStatePayload{"UNMATCHED"}});
        return;
    }
    ctx.vars.slac_state = "MATCHING";
}

StateBase::Result SlacMatching::on_event(EventType ev) {
    using EK = EventKind;
    switch (kind_of(ev)) {
    case EK::SlacState: {
        const auto& p = std::get<SlacStatePayload>(ev.payload);
        if (m_failed)
            return basic_ac_or_mismatch(ctx, api::MismatchReason::SlacFailed);
        if (m_wake_pulse || m_waiting_lock) {
            return {true, nullptr};
        }
        if (p.state == "MATCHED") {
            // The link is matched again; clear the torn-down flag so a later
            // resume that did not tear SLAC down takes the direct path.
            ctx.vars.slac_unmatched = false;
            if (ctx.vars.session && !ctx.vars.selected()) {
                refresh_hlc_offer(ctx);
                const auto& offer = *ctx.vars.session->hlc_offer;
                if (std::none_of(offer.protocols.begin(), offer.protocols.end(), [&](auto protocol) {
                        return protocol != api::CarProtocol::IEC61851 && offers(offer, protocol);
                    }))
                    return basic_ac_or_mismatch(ctx, api::MismatchReason::NoHlcOffer);
            }
            return {false, std::make_unique<V2GNegotiating>(ctx)};
        }
        if (p.state == "MATCHING") {
            m_matching_seen = true;
            return {false, nullptr};
        }
        // A failed match: reset and trigger again while the pilot allows it, as
        // EvManager's iso_wait_slac_matched (car_simulation.cpp:444-466).
        if (p.state == "UNMATCHED" && m_matching_seen) {
            if (m_pilot_allows_matching) {
                ctx.slac_reset();
                start_matching();
            } else {
                m_retry_pending = true;
            }
            return {false, nullptr};
        }
        return {true, nullptr};
    }
    case EK::StateDeadline:
        if (m_wake_pulse) {
            m_wake_pulse = false;
            ctx.set_cp(::types::ev_board_support::EvCpState::B);
            start_matching();
            ctx.arm_timer(m_deadline);
            return {false, nullptr};
        }
        ctx.slac_reset();
        return basic_ac_or_mismatch(ctx, api::MismatchReason::SlacFailed);
    case EK::InletLockUpdate:
        if (ctx.selection_lock_failed()) {
            ctx.slac_reset();
            return stop_session(ctx);
        }
        if (m_waiting_lock && ctx.inlet_lock.power_permitted()) {
            m_waiting_lock = false;
            m_wake_pulse = true;
            ctx.set_cp(::types::ev_board_support::EvCpState::C);
            ctx.arm_timer(kMcsWakePulse);
        }
        return {false, nullptr};
    case EK::BspEvent: {
        using Pilot = ::types::board_support_common::Event;
        const auto pilot = std::get<BspEventPayload>(ev.payload).bsp_event.event;
        if (pilot == Pilot::A || pilot == Pilot::B || pilot == Pilot::C || pilot == Pilot::D) {
            m_pilot_allows_matching = pilot != Pilot::A;
        }
        if (m_pilot_allows_matching && std::exchange(m_retry_pending, false)) {
            ctx.slac_reset();
            start_matching();
        }
        return handle_pilot_event(ev);
    }
    case EK::InternalFault:
        return transition_to_fault(ctx, std::get<InternalFault>(ev.payload));
    case EK::Disable:
        return transition_to_disabled(ctx);
    case EK::QueryState:
        return handle_query_state(ctx, {api::State::SlacMatching, std::nullopt});
    case EK::StopSession:
        // EvManager's stop replaces the SLAC wait with iso_stop_charging
        // (car_simulation.cpp:40-44, 610-616).
        ctx.slac_reset();
        return stop_session(ctx);
    case EK::PauseSession:
    case EK::ResumeSession:
    case EK::SetChargingCurrent:
    case EK::BcbToggle:
        return reject(ev, "slac matching in progress");
    case EK::BspMeasurement:
        ctx.vars.pwm_duty_cycle = std::get<BspMeasurementPayload>(ev.payload).cp_pwm_duty_cycle;
        return {false, nullptr};
    case EK::Enable:
    case EK::IsoDerNegotiated:
    case EK::IsoDerControl:
    case EK::IsoWeldingDetectionFailed:
    case EK::EvInfo:
    case EK::DcEvseLimits:
    case EK::DcEvsePresentCurrent:
    case EK::DcInletVoltage:
    case EK::DcEvsePresentVoltage:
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
