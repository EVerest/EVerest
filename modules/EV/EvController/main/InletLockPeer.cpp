// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "FsmContext.hpp"

namespace module {

bool FsmContext::verify_inlet_lock(InletLock::Hook hook) {
    inlet_lock.decide(hook, sample_behavior<BehaviorHook::InletLockDecision>(behaviors()));
    publish_inlet_lock();
    if (inlet_lock.state() == InletLock::State::LockFailed)
        enqueue(Event{InletLockUpdate{}});
    return inlet_lock.power_permitted();
}

void FsmContext::update_inlet_lock(const InletLockUpdate& update) {
    using Error = InletLockUpdate::Error;
    if (const auto raw = std::get_if<InletLock::Raw>(&update.value)) {
        inlet_lock.feedback(*raw, update.observed_at);
    } else if (const auto error = std::get_if<Error>(&update.value)) {
        switch (*error) {
        case Error::LockFailed:
            inlet_lock.failed(InletLock::Command::Lock);
            break;
        case Error::UnlockFailed:
            inlet_lock.failed(InletLock::Command::Unlock);
            break;
        case Error::LockCleared:
            inlet_lock.cleared(InletLock::Command::Lock);
            break;
        case Error::UnlockCleared:
            inlet_lock.cleared(InletLock::Command::Unlock);
            break;
        }
    } else {
        inlet_lock.expire(update.observed_at);
    }
}

void FsmContext::publish_inlet_lock() {
    const auto current = inlet_lock.status();
    if (m_published_inlet == current) {
        return;
    }
    const bool failed =
        (!m_published_inlet || std::get<0>(*m_published_inlet) != inlet_lock.state()) && !inlet_lock.reason().empty();
    if (failed)
        allow_power_on(false);
    m_publisher(m_topics.everest_to_extern("inlet_lock"), inlet_lock.report().dump());
    if (failed) {
        using API_types::ev_controller::LockFailure;
        const auto reason = inlet_lock.state() == InletLock::State::LockFailed ? LockFailure::InletLockFailed
                                                                               : LockFailure::InletUnlockFailed;
        publish_e2m_fault({API_types::ev_controller::FaultType::InletLock, {}, {}, reason});
        if (vars.iso_session_active && vars.selected()) {
            const auto wire = vars.iso20()         ? InletLock::Wire::Iso20
                              : vars.ac_transfer() ? InletLock::Wire::LegacyAc
                                                   : InletLock::Wire::LegacyDc;
            if (const auto fault = inlet_lock.wire_fault(wire))
                peer_actions.iso.set_connector_lock_fault(std::string(fault->code), std::string(fault->explanation));
        }
    }
    m_published_inlet = current;
}
} // namespace module
