// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "fake_kernel.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <functional>
#include <memory>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <unistd.h>

namespace libtimer {
namespace {
using namespace std::chrono_literals;

constexpr int FIRST_FD = 1 << 20; // above all real ones
constexpr nfds_t ALARMS_PER_THREAD = 2;

std::atomic<FakeKernel*> current_kernel{nullptr};
} // namespace

FakeKernel::FakeKernel() : m_steady_time(1h), m_system_time(1'800'000'000s), m_next_fd(FIRST_FD) {
    current_kernel = this;
}

FakeKernel::~FakeKernel() {
    current_kernel = nullptr;
}

FakeKernel* FakeKernel::current() {
    return current_kernel;
}

FakeKernel::Nanoseconds FakeKernel::steady_time() const {
    const std::lock_guard lock(m_mutex);
    return m_steady_time;
}

FakeKernel::SystemTime FakeKernel::system_time() const {
    const std::lock_guard lock(m_mutex);
    return SystemTime(std::chrono::duration_cast<SystemTime::duration>(m_system_time));
}

void FakeKernel::advance(Nanoseconds step) {
    const std::lock_guard lock(m_mutex);
    m_steady_time += step;
    m_system_time += step;
    m_changed.notify_all();
}

void FakeKernel::shift_system_time(Nanoseconds step) {
    const std::lock_guard lock(m_mutex);
    m_system_time += step;
    m_changed.notify_all();
}

void FakeKernel::run_due() {
    std::unique_lock lock(m_mutex);
    m_changed.wait(lock, [this] { return all_sleep(); });
    std::copy_if(m_sleeping.begin(), m_sleeping.end(), std::inserter(m_released, m_released.end()),
                 [this](int fd) { return expired(fd); });
    m_changed.notify_all();
    m_changed.wait(lock, [this] { return m_released.empty() and all_sleep(); });
}

void FakeKernel::run_freely() {
    const std::lock_guard lock(m_mutex);
    m_free = true;
    m_changed.notify_all();
}

std::optional<FakeKernel::Nanoseconds> FakeKernel::time_until_next() const {
    const std::lock_guard lock(m_mutex);
    std::optional<Nanoseconds> result;
    for (const auto& [fd, alarm] : m_alarms) {
        if (alarm.expiry != 0ns) {
            const auto wait = std::max(alarm.expiry - now(alarm.clock), 0ns);
            result = std::min(result.value_or(wait), wait);
        }
    }
    return result;
}

int FakeKernel::timerfd_create(clockid_t clock) {
    const std::lock_guard lock(m_mutex);
    m_alarms[m_next_fd] = {clock};
    return m_next_fd++;
}

void FakeKernel::timerfd_settime(int fd, const itimerspec& spec) {
    const std::lock_guard lock(m_mutex);
    m_alarms.at(fd).expiry = std::chrono::seconds(spec.it_value.tv_sec) + Nanoseconds(spec.it_value.tv_nsec);
    m_changed.notify_all();
}

void FakeKernel::close(int fd) {
    const std::lock_guard lock(m_mutex);
    m_alarms.erase(fd);
    m_changed.notify_all();
}

void FakeKernel::poll(const pollfd* fds, nfds_t count) {
    if (count != ALARMS_PER_THREAD) {
        std::abort();
    }
    const int fd = fds[0].fd;
    std::unique_lock lock(m_mutex);
    m_sleeping.insert(fd);
    m_changed.notify_all();
    m_changed.wait(lock, [this, fd] { return (m_free or m_released.count(fd) != 0) and expired(fd); });
    m_sleeping.erase(fd);
    m_released.erase(fd);
}

void FakeKernel::clock_gettime(clockid_t clock, timespec& time) const {
    const std::lock_guard lock(m_mutex);
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(now(clock));
    time.tv_sec = static_cast<time_t>(seconds.count());
    time.tv_nsec = static_cast<long>((now(clock) - seconds).count());
}

FakeKernel::Nanoseconds FakeKernel::now(clockid_t clock) const {
    return clock == CLOCK_REALTIME ? m_system_time : m_steady_time;
}

bool FakeKernel::expired(int first_fd) const {
    const auto first = m_alarms.find(first_fd);
    return std::any_of(first, std::next(first, ALARMS_PER_THREAD), [this](const auto& entry) {
        const auto& alarm = entry.second;
        return alarm.expiry != 0ns and alarm.expiry <= now(alarm.clock);
    });
}

bool FakeKernel::all_sleep() const {
    return m_sleeping.size() == m_alarms.size() / ALARMS_PER_THREAD;
}

namespace {
int fake_timerfd_create(clockid_t clock, int flags) {
    auto* kernel = FakeKernel::current();
    return kernel != nullptr ? kernel->timerfd_create(clock) : ::timerfd_create(clock, flags);
}

int fake_timerfd_settime(int fd, int flags, const itimerspec* spec, itimerspec* old) {
    if (fd < FIRST_FD) {
        return ::timerfd_settime(fd, flags, spec, old);
    }
    FakeKernel::current()->timerfd_settime(fd, *spec);
    return 0;
}

int fake_close(int fd) {
    if (fd < FIRST_FD) {
        return ::close(fd);
    }
    FakeKernel::current()->close(fd);
    return 0;
}

int fake_poll(pollfd* fds, nfds_t count, int timeout) {
    if (fds[0].fd < FIRST_FD) {
        return ::poll(fds, count, timeout);
    }
    if (timeout >= 0) {
        ADD_FAILURE() << "the thread wakes up without a deadline";
    }
    FakeKernel::current()->poll(fds, count);
    return 1;
}

int fake_clock_gettime(clockid_t clock, timespec* time) {
    if (const auto* kernel = FakeKernel::current()) {
        kernel->clock_gettime(clock, *time);
        return 0;
    }
    return ::clock_gettime(clock, time);
}
} // namespace

} // namespace libtimer

// The library itself, calling the functions above. The headers it includes are included above, so that the macros do
// not change them.
#include <everest/timer/timer.hpp>

#define timerfd_create  libtimer::fake_timerfd_create
#define timerfd_settime libtimer::fake_timerfd_settime
#define close           libtimer::fake_close
#define poll            libtimer::fake_poll
#define clock_gettime   libtimer::fake_clock_gettime

#include "../lib/timer.cpp"
