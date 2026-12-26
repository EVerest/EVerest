// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <chrono>
#include <ctime>
#include <functional>
#include <memory>
#include <optional>
#include <thread>

namespace everest::lib::timer {

/// A thread that runs the callbacks of the timers built on it, one after the other. An exception from a callback
/// terminates the process.
class TimerThread {
public:
    /// Throws std::system_error when the process is out of descriptors or threads.
    TimerThread();
    TimerThread(const TimerThread&) = delete;
    TimerThread& operator=(const TimerThread&) = delete;
    /// Joins the thread, or detaches it when called from a callback. Timers left on it never run again.
    ~TimerThread();

private:
    friend class Timer;
    class Queue;

    const std::shared_ptr<Queue> m_queue;
    std::thread m_thread;
};

/// Runs a callback after a delay, periodically, or at a point in calendar time.
///
/// Arming and stopping never wait for a running callback, so they may be called from the callback and while holding a
/// lock it takes. Once they return, no callback of the earlier wait starts any more.
class Timer {
public:
    using Callback = std::function<void()>;

    /// The timer has a thread of its own.
    explicit Timer(Callback callback = {});
    /// The timer runs on \p thread, or on a thread of its own when that is null.
    explicit Timer(TimerThread* thread, Callback callback = {});
    Timer(const Timer&) = delete;
    Timer& operator=(const Timer&) = delete;
    /// Stops the timer like \ref stop_and_wait.
    ~Timer();

    /// Runs the callback once after \p delay. Setting the system time does not move it.
    void timeout(std::chrono::nanoseconds delay);
    void timeout(Callback callback, std::chrono::nanoseconds delay);

    /// Runs the callback every \p period, the first time after \p period. A zero or negative period stops the timer.
    /// Setting the system time does not move it. Missed runs are skipped.
    void interval(std::chrono::nanoseconds period);
    void interval(Callback callback, std::chrono::nanoseconds period);

    /// Runs the callback once when the system time reaches \p time, also when that is set in the meantime.
    void at(std::chrono::system_clock::time_point time);
    void at(Callback callback, std::chrono::system_clock::time_point time);

    /// Does not wait for a running callback, which may arm the timer again.
    void stop();

    /// Also waits for a running callback, unless called from it. The timer is stopped afterwards even if that callback
    /// arms it. Deadlocks when the caller holds a lock the callback takes.
    void stop_and_wait();

    /// Whether a wait is armed. A single run counts as disarmed once its callback has started.
    [[nodiscard]] bool is_running() const;

private:
    friend class TimerThread::Queue;
    struct State;
    struct Wait {
        clockid_t clock;
        std::chrono::nanoseconds deadline;
        std::chrono::nanoseconds period;
    };

    /// Replaces the callback unless \p callback is null, then arms the timer, or stops it when \p wait is empty.
    void set(Callback* callback, const std::optional<Wait>& wait);

    const std::unique_ptr<TimerThread> m_own_thread;
    const std::shared_ptr<TimerThread::Queue> m_queue;
    const std::shared_ptr<State> m_state;
};

} // namespace everest::lib::timer
