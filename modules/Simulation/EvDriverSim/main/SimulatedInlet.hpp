// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <chrono>
#include <deque>
#include <generated/types/connector_lock.hpp>
#include <optional>

namespace module {
class SimulatedInlet {
public:
    using Clock = std::chrono::steady_clock;
    using Raw = types::connector_lock::LockState;
    explicit SimulatedInlet(std::chrono::milliseconds delay) : m_delay(delay) {
    }
    void start(Clock::time_point now = Clock::now()) {
        m_pending.clear();
        actuate(m_locked, now);
    }
    void feedback(bool on, Clock::time_point now = Clock::now()) {
        m_publish = on;
        if (!on) {
            m_feedback.reset();
        }
        start(now);
    }
    void actuate(bool lock, Clock::time_point now = Clock::now()) {
        if (lock != m_locked) {
            m_pending.clear();
        }
        m_locked = lock;
        m_confirmed = false;
        if (m_publish) {
            m_pending.push_back(now + m_delay);
        }
    }
    void removed() {
        m_locked = false;
        m_confirmed = false;
        m_pending.clear();
        m_feedback.reset();
    }
    void failed() {
        m_pending.clear();
        m_confirmed = false;
    }
    bool locked() const {
        return m_locked;
    }
    bool removable() const {
        return !m_locked && m_confirmed;
    }
    std::optional<Clock::time_point> deadline() const {
        if (m_pending.empty()) {
            return {};
        }
        return m_pending.front();
    }
    auto last_feedback() const {
        return m_feedback;
    }
    template <typename Publish> bool publish_due(Publish publish, Clock::time_point now = Clock::now()) {
        if (m_pending.empty() || now < m_pending.front()) {
            return false;
        }
        const auto feedback = m_locked ? Raw::Locked : Raw::Unlocked;
        try {
            publish(feedback);
        } catch (...) {
            failed();
            throw;
        }
        m_pending.pop_front();
        m_confirmed = true;
        m_feedback = feedback;
        return true;
    }

private:
    std::chrono::milliseconds m_delay;
    bool m_publish{true};
    bool m_locked{false};
    bool m_confirmed{false};
    std::deque<Clock::time_point> m_pending;
    std::optional<Raw> m_feedback;
};
} // namespace module
