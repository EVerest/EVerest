// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <chrono>
#include <cmath>
#include <everest_api_types/ev_controller/car_profile.hpp>
#include <functional>
#include <generated/types/connector_lock.hpp>
#include <optional>
#include <string_view>
#include <tuple>
#include <utility>

namespace module {
class InletLock {
public:
    using Clock = std::chrono::steady_clock;
    using Raw = types::connector_lock::LockState;
    enum class State {
        Unknown,
        Unlocked,
        Locking,
        Locked,
        Unlocking,
        LockFailed,
        UnlockFailed
    };
    using Policy = everest::lib::API::V1_0::types::ev_controller::InletLockPolicy;
    using Release = everest::lib::API::V1_0::types::ev_controller::LockRelease;
    enum class Hook {
        Plug,
        BeforePower,
        Wake
    };
    enum class Command {
        Lock,
        Unlock
    };
    enum class Confirmation {
        Pending,
        TrustedCommand,
        Feedback,
        Bypassed
    };
    enum class AfterStop {
        End,
        Pause,
        Standby,
        ChargerRestart,
        BasicFallback
    };
    struct AcRelease {
        bool current_stopped;
        bool cp_b;
        bool power_off;
        AfterStop next{AfterStop::End};
    };
    enum class DcSession {
        NotStarted,
        Started,
        StopAcknowledged,
        CommunicationLost
    };
    struct DcRelease {
        DcSession session;
        std::optional<double> present_voltage;
        bool power_off;
        AfterStop next{AfterStop::End};
        bool safe_to_unlock() const;
    };
    static bool below_touch_voltage(double voltage) {
        return std::abs(voltage) < 60.0;
    }
    enum class Wire {
        Closed,
        LegacyAc,
        LegacyDc,
        Iso20
    };
    struct Diagnostic {
        std::string_view code;
        std::string_view explanation;
    };

    explicit InletLock(std::chrono::milliseconds timeout = {}, std::function<void(Command)> command = {}) :
        m_timeout(timeout), m_command(std::move(command)) {
    }
    void release(AcRelease proof, Clock::time_point now = Clock::now());
    void release(DcRelease proof, Clock::time_point now = Clock::now());
    // Unlocks without the release proof, retrying an unlock the actuator reported failed.
    void force_unlock(Clock::time_point now = Clock::now());
    bool actuated() const {
        return static_cast<bool>(m_command);
    }
    auto status() const {
        return std::make_tuple(state(), raw(), confirmation(), m_release);
    }
    nlohmann::json report() const;
    Raw raw() const {
        return m_raw;
    }
    void decide(Hook hook, Policy policy, Clock::time_point now = Clock::now());
    void feedback(Raw raw, Clock::time_point now = Clock::now());
    void expire(Clock::time_point now = Clock::now());
    auto deadline() const {
        return m_deadline;
    }
    std::string_view reason() const;
    std::optional<Diagnostic> wire_fault(Wire wire) const;
    void failed(Command command);
    void disconnected(Clock::time_point now = Clock::now());
    void retry_early_dc(bool mated_at_cp_b_in_recovery_window, Clock::time_point now = Clock::now());
    void cleared(Command command);
    bool removal_permitted() const {
        return m_state == State::Unlocked && !m_release_required && (m_bypassed || m_raw == Raw::Unlocked);
    }
    bool power_permitted() const {
        return state() == State::Locked;
    }
    State state() const {
        return m_state;
    }
    Confirmation confirmation() const {
        return m_bypassed ? Confirmation::Bypassed : m_confirmation;
    }

private:
    void request_unlock(Clock::time_point now, Release why);
    void issue_unlock(Clock::time_point now);
    void dispatch(Command command);
    std::chrono::milliseconds m_timeout;
    std::function<void(Command)> m_command;
    std::optional<Clock::time_point> m_deadline;
    Clock::time_point m_unlock_issued{Clock::time_point::min()};
    Raw m_raw{Raw::Unknown};
    bool m_locked_latch{false};
    bool m_release_required{false};
    bool m_bypassed{!m_command};
    bool m_early_attempt{false};
    bool m_retried{false};
    std::optional<Release> m_release;
    bool m_unlock_error{false};
    // An unlock is in flight for a cable already removed, so a new plug may lock.
    bool m_unplugged{false};
    State m_state{m_bypassed ? State::Locked : State::Unknown};
    Confirmation m_confirmation{Confirmation::Pending};
};
} // namespace module
