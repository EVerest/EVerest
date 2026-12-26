// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <ctime>
#include <map>
#include <mutex>
#include <optional>
#include <set>

#include <poll.h>
#include <sys/timerfd.h>

namespace libtimer {

/// The clocks and timerfds that all timer threads use while it exists. The test moves the time, the system time
/// included, and decides when the threads get their turn.
///
/// Until \ref run_freely is called, a timer thread cannot end, so call it before one is destroyed.
class FakeKernel {
public:
    using Nanoseconds = std::chrono::nanoseconds;
    using SystemTime = std::chrono::system_clock::time_point;

    FakeKernel();
    FakeKernel(const FakeKernel&) = delete;
    FakeKernel& operator=(const FakeKernel&) = delete;
    FakeKernel(FakeKernel&&) = delete;
    FakeKernel& operator=(FakeKernel&&) = delete;
    ~FakeKernel();

    /// Null while the timer threads use the real kernel.
    static FakeKernel* current();

    [[nodiscard]] Nanoseconds steady_time() const;
    [[nodiscard]] SystemTime system_time() const;
    /// Lets time pass on both clocks.
    void advance(Nanoseconds step);
    /// Sets the system time \p step further.
    void shift_system_time(Nanoseconds step);

    /// Lets the timer threads run what is due, once, and waits until they sleep again.
    void run_due();
    /// From now on the timer threads run as soon as something is due.
    void run_freely();
    /// How long the timer threads sleep.
    [[nodiscard]] std::optional<Nanoseconds> time_until_next() const;

    int timerfd_create(clockid_t clock);
    void timerfd_settime(int fd, const itimerspec& spec);
    void close(int fd);
    void poll(const pollfd* fds, nfds_t count);
    void clock_gettime(clockid_t clock, timespec& time) const;

private:
    struct Alarm {
        clockid_t clock;
        Nanoseconds expiry{0}; // zero: disarmed
    };

    [[nodiscard]] Nanoseconds now(clockid_t clock) const;
    [[nodiscard]] bool expired(int first_fd) const;
    [[nodiscard]] bool all_sleep() const;

    mutable std::mutex m_mutex;
    std::condition_variable m_changed;
    Nanoseconds m_steady_time;
    Nanoseconds m_system_time;
    std::map<int, Alarm> m_alarms;
    int m_next_fd;
    bool m_free{false};
    // timer threads, by the first descriptor they poll
    std::set<int> m_sleeping;
    std::set<int> m_released;
};

} // namespace libtimer
