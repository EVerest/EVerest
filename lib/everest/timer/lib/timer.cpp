// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <everest/timer/timer.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <system_error>
#include <utility>
#include <vector>

#include <poll.h>
#include <sys/timerfd.h>
#include <unistd.h>

namespace everest::lib::timer {

namespace {
using std::chrono::nanoseconds;

nanoseconds now(clockid_t clock) {
    timespec time{};
    ::clock_gettime(clock, &time);
    return std::chrono::seconds(time.tv_sec) + nanoseconds(time.tv_nsec);
}

/// Limits \p duration to 100 years, so that no deadline overflows.
nanoseconds limited(nanoseconds duration) {
    constexpr nanoseconds LIMIT = std::chrono::hours(100 * 365 * 24);
    return std::clamp(duration, -LIMIT, LIMIT);
}
} // namespace

/// Protected by the mutex of the queue. Outlives its timer when a callback destroys that.
struct Timer::State {
    static Wait after(nanoseconds delay) {
        return {CLOCK_MONOTONIC, now(CLOCK_MONOTONIC) + limited(delay), {}};
    }
    static std::optional<Wait> every(nanoseconds period) {
        if (period <= nanoseconds::zero()) {
            return std::nullopt;
        }
        auto wait = after(period);
        wait.period = limited(period);
        return wait;
    }
    static Wait at(std::chrono::system_clock::time_point time) {
        return {CLOCK_REALTIME, std::max<nanoseconds>(time.time_since_epoch(), nanoseconds::zero()), {}};
    }

    std::shared_ptr<const Callback> callback; // null if there is none
    Wait wait{};
    std::uint64_t arm_id{0}; // counts up over all timers of the thread, zero while the timer is not armed
    int waiting{0};          // stop_and_wait calls in progress, during which the timer cannot be armed
};

class TimerThread::Queue {
public:
    using Timer = everest::lib::timer::Timer;
    using TimerPtr = std::shared_ptr<Timer::State>;

    Queue() {
        for (auto& alarm : m_alarms) {
            alarm.fd = ::timerfd_create(alarm.clock, TFD_NONBLOCK | TFD_CLOEXEC);
            if (alarm.fd < 0) {
                const auto error = errno;
                close_alarms();
                throw std::system_error(error, std::generic_category(), "TimerThread");
            }
        }
    }
    Queue(const Queue&) = delete;
    Queue& operator=(const Queue&) = delete;
    ~Queue() {
        close_alarms();
    }

    void run() {
        std::array<pollfd, 2> fds{{{m_alarms[0].fd, POLLIN, 0}, {m_alarms[1].fd, POLLIN, 0}}};
        std::unique_lock lock(mutex);
        m_thread = std::this_thread::get_id();
        while (not m_quit) {
            set_alarms();
            lock.unlock();
            ::poll(fds.data(), fds.size(), -1);
            lock.lock();
            run_due_timers(lock);
        }
    }

    void quit() {
        const std::lock_guard lock(mutex);
        m_quit = true;
        set_alarms();
    }

    void set(const TimerPtr& timer, const std::optional<Timer::Wait>& wait) {
        disarm(*timer);
        if (wait and timer->callback != nullptr and timer->waiting == 0) {
            timer->wait = *wait;
            arm(timer);
        }
        set_alarms();
    }

    void wait_for_callback(Timer::State& timer, std::unique_lock<std::mutex>& lock) {
        if (m_running == &timer and m_thread != std::this_thread::get_id()) {
            ++timer.waiting;
            m_callback_done.wait(lock, [&] { return m_running != &timer; });
            --timer.waiting;
        }
    }

    std::mutex mutex; // protects everything, never held while a callback runs or is released

private:
    struct Alarm {
        clockid_t clock;
        int fd;
        // by deadline, those with the same one in the order they were armed
        std::map<std::pair<nanoseconds, std::uint64_t>, TimerPtr> timers;
    };

    void close_alarms() const {
        for (const auto& alarm : m_alarms) {
            if (alarm.fd >= 0) {
                ::close(alarm.fd);
            }
        }
    }

    /// Lets the alarm of each clock go off at its earliest deadline, or at once to end the thread. The kernel moves the
    /// alarm of CLOCK_REALTIME when the system time is set.
    void set_alarms() const {
        for (const auto& alarm : m_alarms) {
            itimerspec spec{}; // disarms the alarm
            if (m_quit or not alarm.timers.empty()) {
                const auto deadline = m_quit ? nanoseconds::zero() : alarm.timers.begin()->first.first;
                const auto time = std::max(deadline, nanoseconds(1));
                const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(time);
                spec.it_value.tv_sec = static_cast<time_t>(seconds.count());
                spec.it_value.tv_nsec = static_cast<long>((time - seconds).count());
            }
            ::timerfd_settime(alarm.fd, TFD_TIMER_ABSTIME, &spec, nullptr);
        }
    }

    Alarm& alarm_of(const Timer::State& timer) {
        return timer.wait.clock == CLOCK_MONOTONIC ? m_alarms[0] : m_alarms[1];
    }

    void arm(const TimerPtr& timer) {
        const auto arm_id = ++m_last_arm;
        alarm_of(*timer).timers.emplace(std::pair(timer->wait.deadline, arm_id), timer);
        timer->arm_id = arm_id;
    }

    void disarm(Timer::State& timer) {
        alarm_of(timer).timers.erase({timer.wait.deadline, timer.arm_id});
        timer.arm_id = 0;
    }

    /// Runs what is due now, the most overdue timer first. What a callback arms waits for the next call, so that it
    /// cannot starve the other timers.
    void run_due_timers(std::unique_lock<std::mutex>& lock) {
        struct Due {
            nanoseconds overdue;
            std::uint64_t arm_id;
            TimerPtr timer;
        };
        std::vector<Due> due;
        for (const auto& alarm : m_alarms) {
            const auto time = now(alarm.clock);
            for (const auto& [key, timer] : alarm.timers) {
                const auto [deadline, arm_id] = key;
                if (deadline > time) {
                    break;
                }
                due.push_back({time - deadline, arm_id, timer});
            }
        }
        std::stable_sort(due.begin(), due.end(), [](const Due& a, const Due& b) { return a.overdue > b.overdue; });
        for (const auto& [overdue, arm_id, timer] : due) {
            // an earlier callback may have stopped or armed it, or destroyed the thread
            if (timer->arm_id == arm_id and not m_quit) {
                run_callback(timer, lock);
            }
        }
    }

    /// Entered and left with \p lock held, which is released while the callback runs.
    void run_callback(const TimerPtr& timer, std::unique_lock<std::mutex>& lock) {
        disarm(*timer);
        auto& wait = timer->wait;
        if (wait.period > nanoseconds::zero()) {
            const auto time = now(wait.clock);
            wait.deadline += wait.period;
            if (wait.deadline <= time) {
                wait.deadline = time + wait.period;
            }
            arm(timer);
        }
        m_running = timer.get();
        auto callback = timer->callback;
        lock.unlock();
        (*callback)();
        callback.reset(); // so that whoever waits for the callback also waits until its captures are released
        lock.lock();
        m_running = nullptr;
        m_callback_done.notify_all();
    }

    std::array<Alarm, 2> m_alarms{{{CLOCK_MONOTONIC, -1, {}}, {CLOCK_REALTIME, -1, {}}}};
    std::uint64_t m_last_arm{0};
    const Timer::State* m_running{nullptr}; // whose callback runs on m_thread
    std::thread::id m_thread;
    std::condition_variable m_callback_done;
    bool m_quit{false};
};

TimerThread::TimerThread() : m_queue(std::make_shared<Queue>()), m_thread([queue = m_queue] { queue->run(); }) {
}

TimerThread::~TimerThread() {
    m_queue->quit();
    if (m_thread.get_id() == std::this_thread::get_id()) {
        m_thread.detach();
    } else {
        m_thread.join();
    }
}

Timer::Timer(Callback callback) : Timer(nullptr, std::move(callback)) {
}

Timer::Timer(TimerThread* thread, Callback callback) :
    m_own_thread(thread == nullptr ? std::make_unique<TimerThread>() : nullptr),
    m_queue(thread == nullptr ? m_own_thread->m_queue : thread->m_queue),
    m_state(std::make_shared<State>()) {
    set(&callback, std::nullopt);
}

Timer::~Timer() {
    stop_and_wait();
    Callback none;
    set(&none, std::nullopt);
}

void Timer::timeout(nanoseconds delay) {
    set(nullptr, State::after(delay));
}

void Timer::timeout(Callback callback, nanoseconds delay) {
    set(&callback, State::after(delay));
}

void Timer::interval(nanoseconds period) {
    set(nullptr, State::every(period));
}

void Timer::interval(Callback callback, nanoseconds period) {
    set(&callback, State::every(period));
}

void Timer::at(std::chrono::system_clock::time_point time) {
    set(nullptr, State::at(time));
}

void Timer::at(Callback callback, std::chrono::system_clock::time_point time) {
    set(&callback, State::at(time));
}

void Timer::stop() {
    set(nullptr, std::nullopt);
}

void Timer::stop_and_wait() {
    std::unique_lock lock(m_queue->mutex);
    m_queue->set(m_state, std::nullopt);
    m_queue->wait_for_callback(*m_state, lock);
}

bool Timer::is_running() const {
    const std::lock_guard lock(m_queue->mutex);
    return m_state->arm_id != 0;
}

void Timer::set(Callback* callback, const std::optional<Wait>& wait) {
    std::shared_ptr<const Callback> shared;
    if (callback != nullptr and *callback) {
        shared = std::make_shared<const Callback>(std::move(*callback));
    }
    const std::lock_guard lock(m_queue->mutex);
    if (callback != nullptr) {
        m_state->callback.swap(shared); // the previous one is released after the lock
    }
    m_queue->set(m_state, wait);
}

} // namespace everest::lib::timer
