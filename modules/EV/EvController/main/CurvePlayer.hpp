// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include "Events.hpp"

#include <everest_api_types/ev_controller/API.hpp>

#include <chrono>
#include <cstddef>
#include <optional>
#include <vector>

namespace module {

class FsmContext;

// Offsets are relative to append_steps; points due together fire in insertion order.
struct CurveStep {
    std::chrono::milliseconds at;
    Event ev;
};

// Plays the session curve on the car's event loop.
class CurvePlayer {
public:
    void on_timer_fire(FsmContext& ctx);
    void reset();
    bool active() const {
        return next_pending().has_value();
    }
    // Number of stored steps, including steps that have fired.
    std::size_t step_count() const {
        return steps_.size();
    }

    // Append a contiguous block and return its first index. Offsets are relative to this call.
    // A looping block repeats even if its first step fires before this call returns.
    std::size_t append_steps(std::vector<CurveStep> steps, bool loop, FsmContext& ctx);

    // Repeat [begin_idx, end_idx) as soon as its last pending step fires. Other steps retain their due times.
    // Invalid ranges are logged and ignored.
    void mark_loop(std::size_t begin_idx, std::size_t end_idx);

private:
    struct Slot {
        CurveStep step;
        bool pending{true};
    };

    void arm_next(FsmContext& ctx);
    // The pending step due earliest, the lowest index among those due together.
    std::optional<std::size_t> next_pending() const;
    // Once no step of the loop body is pending, make it pending again and shift
    // the body's clock so its earliest step is due now.
    void try_rewind_loop();
    void clear_loop();
    // Whether the step repeats on rewind.
    bool within_loop_body(std::size_t idx) const;
    // When steps_[idx] is due, as an offset from start_at_.
    std::chrono::milliseconds due_at(std::size_t idx) const;
    // Enqueue the step and rewind if it completes a loop.
    void dispatch(std::size_t idx, FsmContext& ctx);

    // Fired steps stay in place, so indices handed to mark_loop stay valid.
    std::vector<Slot> steps_;
    std::chrono::steady_clock::time_point start_at_{};
    std::optional<std::size_t> loop_start_idx_;
    std::optional<std::size_t> loop_end_idx_;
    // How far the loop body's rewinds have moved its clock from start_at_.
    std::chrono::milliseconds loop_shift_{0};
};

} // namespace module
