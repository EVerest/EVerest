// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

///
/// @file timer.hpp
/// @brief Stub for the timer, without threads
///
/// This file is a stub for the timer. It just replaces the class, stores the callback and stores which methods are
/// called. The callback is not called itself, since it is stored, it can be called in a test for example. This makes
/// it easier to test classes that use the timer. Currently, with this implementation, only one timer per class under
/// test is possible, or at least only one callback can be stored at a time. If there is more needed, the timer_stub
/// file needs to be changed.
/// The callback is stored in timer_stub and can be requested from there.
///
/// @warning Only include this file if it can not conflict with the library!!!

#pragma once

#include <chrono>
#include <functional>
#include <utility>

#include "../../timer_stub.hpp"

namespace everest::lib::timer {

class TimerThread {};

class Timer {
public:
    using Callback = std::function<void()>;

    explicit Timer(Callback callback = {}) : Timer(nullptr, std::move(callback)) {
    }

    explicit Timer(TimerThread* /*thread*/, Callback callback = {}) {
        if (callback) {
            timer_stub_set_callback(std::move(callback));
        }
    }

    Timer(const Timer&) = delete;
    Timer& operator=(const Timer&) = delete;

    void at(Callback callback, std::chrono::system_clock::time_point time) {
        timer_stub_set_callback(std::move(callback));
        this->at(time);
    }

    void at(std::chrono::system_clock::time_point /*time*/) {
        timer_stub_at_called(1);
    }

    void interval(Callback callback, std::chrono::nanoseconds period) {
        timer_stub_set_callback(std::move(callback));
        this->interval(period);
    }

    void interval(std::chrono::nanoseconds /*period*/) {
        timer_stub_interval_called(1);
    }

    void timeout(Callback callback, std::chrono::nanoseconds delay) {
        timer_stub_set_callback(std::move(callback));
        this->timeout(delay);
    }

    void timeout(std::chrono::nanoseconds delay) {
        timer_stub_set_timeout_interval_ms(std::chrono::duration_cast<std::chrono::milliseconds>(delay).count());
        timer_stub_timeout_called(1);
    }

    void stop() {
        timer_stub_stop_called(1);
    }

    void stop_and_wait() {
        timer_stub_stop_called(1);
    }
};

} // namespace everest::lib::timer
