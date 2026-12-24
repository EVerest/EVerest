// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "InletLock.hpp"
#include <array>
#include <cmath>

namespace module {
void InletLock::decide(Hook hook, Policy policy, Clock::time_point now) {
    if (hook != Hook::Plug) {
        m_early_attempt = false;
    }
    if ((m_state == State::Unlocking && !m_unplugged) || m_state == State::UnlockFailed ||
        m_state == State::LockFailed || m_state == State::Locking) {
        return;
    }
    const bool was_bypassed = m_bypassed;
    m_bypassed = !m_command || policy == Policy::None;
    if (m_bypassed) {
        m_state = State::Locked;
        return;
    }
    if (was_bypassed) {
        m_state = State::Unknown;
        m_confirmation = Confirmation::Pending;
    }
    if (m_state == State::Locked) {
        return;
    }
    if (hook == Hook::Plug && policy == Policy::LockBeforePower) {
        return;
    }
    m_early_attempt = hook == Hook::Plug;
    m_state = State::Locking;
    if (m_locked_latch || m_timeout.count() == 0) {
        m_state = State::Locked;
        m_confirmation = m_locked_latch ? Confirmation::Feedback : Confirmation::TrustedCommand;
    } else {
        m_deadline = now + m_timeout;
    }
    m_release_required = true;
    dispatch(Command::Lock);
}
void InletLock::feedback(Raw raw, Clock::time_point now) {
    if (now < m_unlock_issued) {
        return;
    }
    expire(now);
    m_raw = raw;
    if (m_state == State::Unlocking) {
        if (raw == Raw::Unlocked) {
            m_state = State::Unlocked;
            m_release_required = false;
        }
        return;
    }
    if (raw == Raw::Locked) {
        m_locked_latch = true;
        m_release_required = true;
    }
    if (raw == Raw::Unlocked && m_locked_latch) {
        m_locked_latch = false;
        if (m_state == State::Locked && !m_bypassed)
            failed(Command::Lock);
    }
    if (m_state == State::Unknown && raw == Raw::Unlocked) {
        m_state = State::Unlocked;
    }
    if (m_state == State::Locking && raw == Raw::Locked) {
        m_deadline.reset();
        m_state = State::Locked;
        m_confirmation = Confirmation::Feedback;
    }
}
void InletLock::release(AcRelease proof, Clock::time_point now) {
    if (proof.next == AfterStop::End && proof.current_stopped && proof.cp_b && proof.power_off) {
        request_unlock(now, Release::Proven);
    }
}
bool InletLock::DcRelease::safe_to_unlock() const {
    return next == AfterStop::End && session != DcSession::Started && power_off && present_voltage &&
           below_touch_voltage(*present_voltage);
}

void InletLock::release(DcRelease proof, Clock::time_point now) {
    if (proof.safe_to_unlock()) {
        request_unlock(now, Release::Proven);
    }
}
void InletLock::request_unlock(Clock::time_point now, Release why) {
    const bool forced = why == Release::Forced && m_command;
    if (!forced && m_bypassed && !m_release_required) {
        m_state = State::Unlocked;
        m_release = why;
        return;
    }
    if (!m_command || m_state == State::Unlocking ||
        (!forced && (m_unlock_error || (m_state == State::Unlocked && !m_release_required)))) {
        return;
    }
    m_release = why;
    issue_unlock(now);
}
void InletLock::issue_unlock(Clock::time_point now) {
    m_unplugged = false;
    m_unlock_issued = now;
    m_bypassed = false;
    m_locked_latch = false;
    m_raw = Raw::Unknown;
    m_deadline.reset();
    m_state = State::Unlocking;
    m_confirmation = Confirmation::Pending;
    dispatch(Command::Unlock);
}
void InletLock::failed(Command command) {
    if (command == Command::Unlock && m_state == State::Unlocking) {
        m_unlock_error = true;
        m_state = State::UnlockFailed;
    }
    if (command == Command::Lock && (m_state == State::Locking || m_state == State::Locked)) {
        m_deadline.reset();
        m_bypassed = false;
        m_state = State::LockFailed;
        m_confirmation = Confirmation::Pending;
    }
}

void InletLock::cleared(Command command) {
    if (command == Command::Unlock) {
        m_unlock_error = false;
    }
}
void InletLock::retry_early_dc(bool mated_at_cp_b_in_recovery_window, Clock::time_point now) {
    if (m_state != State::LockFailed || !m_early_attempt || m_retried || !mated_at_cp_b_in_recovery_window) {
        return;
    }
    m_retried = true;
    m_state = State::Unknown;
    decide(Hook::Plug, Policy::LockOnPlug, now);
}
void InletLock::force_unlock(Clock::time_point now) {
    request_unlock(now, Release::Forced);
}
void InletLock::disconnected(Clock::time_point now) {
    const bool owed = m_command && (m_release_required || m_locked_latch);
    m_release.reset();
    m_release_required = false;
    m_unlock_error = false;
    m_retried = false;
    m_deadline.reset();
    m_bypassed = !m_command;
    m_confirmation = Confirmation::Pending;
    if (m_state != State::Unlocking) {
        m_raw = Raw::Unknown;
        m_locked_latch = false;
        m_state = State::Unlocked;
        if (owed)
            issue_unlock(now);
    }
    m_unplugged = m_state == State::Unlocking;
}
void InletLock::expire(Clock::time_point now) {
    if (m_deadline && now >= *m_deadline) {
        m_deadline.reset();
        m_bypassed = false;
        m_state = State::LockFailed;
    }
}

void InletLock::dispatch(Command command) {
    if (command == Command::Lock) {
        m_release.reset();
    }
    try {
        m_command(command);
    } catch (...) {
        failed(command);
        if (command == Command::Unlock) {
            m_unlock_error = false;
        }
    }
}

std::string_view InletLock::reason() const {
    if (m_state == State::LockFailed) {
        return "inlet_lock_failed";
    }
    if (m_state == State::UnlockFailed) {
        return "inlet_unlock_failed";
    }
    return {};
}
std::optional<InletLock::Diagnostic> InletLock::wire_fault(Wire wire) const {
    if (reason().empty()) {
        return {};
    }
    constexpr std::string_view code = "FAILED_ChargerConnectorLockFault";
    // The example in the ISO 15118-20 NOTE on EVTerminationCode; no published edition defines the code yet.
    constexpr std::string_view iso20_code = "urn:iso:std:iso:15118:-20:EVTerminationCode:ChargerConnectorLockFault";
    switch (wire) {
    case Wire::LegacyDc:
        return Diagnostic{code, {}};
    case Wire::Iso20:
        return Diagnostic{iso20_code, code};
    case Wire::LegacyAc:
    case Wire::Closed:
        return {};
    }
    return {};
}

nlohmann::json InletLock::report() const {
    static constexpr std::array states{"Unknown",   "Unlocked",   "Locking",     "Locked",
                                       "Unlocking", "LockFailed", "UnlockFailed"};
    static constexpr std::array sources{"pending", "trusted_command", "feedback", "bypassed"};
    nlohmann::json result{{"state", states.at(static_cast<size_t>(state()))},
                          {"confirmation", sources.at(static_cast<size_t>(confirmation()))},
                          {"lock_state", raw()},
                          {"bypassed", m_bypassed}};
    if (!reason().empty()) {
        result["reason"] = reason();
    }
    if (m_release) {
        static constexpr std::array releases{"proven", "forced"};
        result["release"] = releases.at(static_cast<size_t>(*m_release));
    }
    return result;
}
} // namespace module
