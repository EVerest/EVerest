// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>

#include <everest/logging.hpp>
#include <everest/timer/timer.hpp>
#include <ocpp/common/types.hpp>

namespace ocpp {

/// \brief Runs a callback at every multiple of an interval, counted from a start point in calendar time. The destructor
/// waits for a running callback.
class ClockAlignedTimer {
public:
    using system_time_point = std::chrono::time_point<std::chrono::system_clock>;

    /// \param timer_thread runs the callback; when null, the timer has a thread of its own
    explicit ClockAlignedTimer(everest::lib::timer::TimerThread* timer_thread = nullptr) : timer(timer_thread) {
    }

    /// \brief Runs \p callback every \p interval from \p start_point on, instead of what ran before. Runs that a slow
    /// callback misses are skipped. An \p interval that is not positive stops the timer.
    /// \returns the time of the first run
    system_time_point interval_starting_from(const std::function<void()>& callback, const std::chrono::seconds interval,
                                             const system_time_point start_point) {
        const std::lock_guard<std::mutex> lock(this->mutex);
        const auto expected_schedule = ++this->schedule;
        if (callback == nullptr or interval <= std::chrono::seconds::zero()) {
            this->timer.stop();
            return {};
        }

        const auto first_run = get_next_timepoint(interval, start_point);
        this->timer.at(
            [this, callback, interval, start_point, expected_schedule]() {
                callback();
                const std::lock_guard<std::mutex> lock(this->mutex);
                if (this->schedule == expected_schedule) {
                    this->timer.at(get_next_timepoint(interval, start_point));
                }
            },
            first_run);
        return first_run;
    }

    /// \brief Stops the timer, also when called during a run, which finishes
    void stop() {
        const std::lock_guard<std::mutex> lock(this->mutex);
        ++this->schedule;
        this->timer.stop();
    }

    /// \brief Stops the timer and waits for a callback running on another thread. Do not call this while holding a lock
    /// the callback takes.
    void stop_and_wait() {
        this->stop();
        this->timer.stop_and_wait();
    }

private:
    static system_time_point get_next_timepoint(const std::chrono::seconds interval,
                                                const system_time_point start_point) {
        const auto elapsed = std::chrono::system_clock::now() - start_point;
        // The first run is not before the start point
        const auto next_time =
            elapsed > elapsed.zero() ? start_point + (elapsed / interval + 1) * interval : start_point;
        EVLOG_debug << "Clock aligned interval every " << interval.count() << " seconds, starting at "
                    << ocpp::DateTime(date::utc_clock::from_sys(start_point))
                    << ". Next one at: " << ocpp::DateTime(date::utc_clock::from_sys(next_time));
        EVLOG_debug << "This amounts to " << std::chrono::seconds(std::chrono::hours(24)) / interval
                    << " samples per day";
        return next_time;
    }

    std::mutex mutex;          // not held while the callback runs
    std::uint64_t schedule{0}; // counts starts and stops, so that a run arms the timer only if none came in between

    // Declared last so it is destroyed first, waiting for a running callback while the members it uses still exist
    everest::lib::timer::Timer timer;
};

} // namespace ocpp
