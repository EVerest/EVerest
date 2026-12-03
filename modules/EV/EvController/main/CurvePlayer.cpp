// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "CurvePlayer.hpp"

#include "Events.hpp"
#include "FsmContext.hpp"

#include <everest/logging.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <utility>

namespace module {

void CurvePlayer::reset() {
    clear_loop();
    m_steps.clear();
}

void CurvePlayer::clear_loop() {
    if (m_loop_start_idx.has_value() && m_loop_end_idx.has_value()) {
        // The body keeps the due times its rewinds gave it.
        for (std::size_t i = *m_loop_start_idx; i < *m_loop_end_idx; ++i) {
            m_steps[i].step.at += m_loop_shift;
        }
    }
    m_loop_start_idx.reset();
    m_loop_end_idx.reset();
    m_loop_shift = std::chrono::milliseconds{0};
}

std::optional<std::size_t> CurvePlayer::next_pending() const {
    std::optional<std::size_t> next;
    for (std::size_t i = 0; i < m_steps.size(); ++i) {
        if (m_steps[i].pending && (!next.has_value() || due_at(i) < due_at(*next))) {
            next = i;
        }
    }
    return next;
}

void CurvePlayer::try_rewind_loop() {
    if (!m_loop_start_idx.has_value() || !m_loop_end_idx.has_value()) {
        return;
    }
    const auto body_begin = m_steps.begin() + static_cast<std::ptrdiff_t>(*m_loop_start_idx);
    const auto body_end = m_steps.begin() + static_cast<std::ptrdiff_t>(*m_loop_end_idx);
    if (std::any_of(body_begin, body_end, [](const Slot& s) { return s.pending; })) {
        return;
    }
    std::for_each(body_begin, body_end, [](Slot& s) { s.pending = true; });
    // Rewinding the body preserves due times of points outside it.
    const auto earliest =
        std::min_element(body_begin, body_end, [](const Slot& a, const Slot& b) { return a.step.at < b.step.at; });
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - m_start_at);
    m_loop_shift = elapsed - earliest->step.at;
}

bool CurvePlayer::within_loop_body(std::size_t idx) const {
    return m_loop_start_idx.has_value() && m_loop_end_idx.has_value() && idx >= *m_loop_start_idx &&
           idx < *m_loop_end_idx;
}

std::chrono::milliseconds CurvePlayer::due_at(std::size_t idx) const {
    return m_steps[idx].step.at + (within_loop_body(idx) ? m_loop_shift : std::chrono::milliseconds{0});
}

void CurvePlayer::dispatch(std::size_t idx, FsmContext& ctx) {
    // A loop reuses its stored event on the next pass.
    if (within_loop_body(idx)) {
        ctx.enqueue(m_steps[idx].step.ev);
    } else {
        ctx.enqueue(std::move(m_steps[idx].step.ev));
    }
    m_steps[idx].pending = false;
    try_rewind_loop();
}

void CurvePlayer::arm_next(FsmContext& ctx) {
    // A zero delay disarms the timerfd. Dispatch due steps inline, with a bound for loops that never advance.
    const std::size_t max_iterations = m_steps.size() + 128;
    std::size_t iterations = 0;
    while (const auto idx = next_pending()) {
        if (++iterations > max_iterations) {
            // A timer retry would keep a zero-duration loop running indefinitely.
            EVLOG_warning << "CurvePlayer: marked loop has no forward progress; "
                             "disarming the loop and running the remaining steps once";
            clear_loop();
        }
        auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - m_start_at);
        auto delay_ms = due_at(*idx) - elapsed;
        if (delay_ms > std::chrono::milliseconds(0)) {
            ctx.arm_curve_timer(delay_ms);
            return;
        }
        dispatch(*idx, ctx);
    }
}

std::size_t CurvePlayer::append_steps(std::vector<CurveStep> steps, bool loop, FsmContext& ctx) {
    if (steps.empty()) {
        return m_steps.size();
    }
    if (!active()) {
        m_start_at = std::chrono::steady_clock::now();
    }

    // Rebase onto the running curve's clock. The offsets arrive relative to
    // this call; m_steps is keyed on time since m_start_at.
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - m_start_at);
    const auto first_idx = m_steps.size();
    for (auto& s : steps) {
        s.at += elapsed;
        m_steps.push_back(Slot{std::move(s)});
    }

    // A point at offset zero can fire inside arm_next, so mark the loop first.
    if (loop) {
        mark_loop(first_idx, m_steps.size());
    }

    arm_next(ctx);
    return first_idx;
}

void CurvePlayer::mark_loop(std::size_t begin_idx, std::size_t end_idx) {
    if (begin_idx >= end_idx || end_idx > m_steps.size()) {
        EVLOG_warning << "CurvePlayer: invalid mark_loop range [" << begin_idx << ", " << end_idx
                      << ") for step_count=" << m_steps.size() << "; ignoring";
        return;
    }
    clear_loop();
    m_loop_start_idx = begin_idx;
    m_loop_end_idx = end_idx;
}

void CurvePlayer::on_timer_fire(FsmContext& ctx) {
    const auto idx = next_pending();
    if (!idx.has_value()) {
        return;
    }
    dispatch(*idx, ctx);
    arm_next(ctx);
}

} // namespace module
