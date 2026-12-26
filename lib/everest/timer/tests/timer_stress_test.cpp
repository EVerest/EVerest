// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

// Random operations and thread interleavings, best run with a sanitizer. Each test repeats for
// EVEREST_TIMER_STRESS_MS milliseconds (default 200). A failure prints its seed; EVEREST_TIMER_STRESS_SEED repeats
// it, which reproduces the model test exactly.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <future>
#include <iostream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <pthread.h>
#include <sys/resource.h>
#include <unistd.h>

#include <gtest/gtest.h>

#include <everest/timer/timer.hpp>

#include "fake_kernel.hpp"
#include "watchdog.hpp"

namespace libtimer {
namespace {

using namespace std::chrono_literals;
using everest::lib::timer::Timer;
using everest::lib::timer::TimerThread;
using std::chrono::nanoseconds;
using SteadyClock = std::chrono::steady_clock;

std::uint64_t from_environment(const char* name, std::uint64_t fallback) {
    const char* value = std::getenv(name);
    return value != nullptr ? std::strtoull(value, nullptr, 10) : fallback;
}

class Random {
public:
    explicit Random(std::uint64_t seed) : m_engine(seed) {
    }

    /// A number from \p low to \p high, both included
    int between(int low, int high) {
        return std::uniform_int_distribution<int>(low, high)(m_engine);
    }

    bool one_in(int n) {
        return between(1, n) == 1;
    }

    std::chrono::microseconds short_delay() {
        return std::chrono::microseconds(one_in(3) ? 0 : between(1, 200));
    }

private:
    std::mt19937_64 m_engine;
};

class TimerStressTest : public ::testing::Test {
protected:
    TimerStressTest() :
        budget(from_environment("EVEREST_TIMER_STRESS_MS", 200)),
        seed(from_environment("EVEREST_TIMER_STRESS_SEED", std::random_device{}())),
        watchdog(std::chrono::duration_cast<std::chrono::seconds>(budget) + 60s),
        m_trace(__FILE__, __LINE__, "EVEREST_TIMER_STRESS_SEED=" + std::to_string(seed)),
        m_end(SteadyClock::now() + budget) {
    }

    ~TimerStressTest() override {
        if (HasFailure()) {
            std::cerr << "EVEREST_TIMER_STRESS_SEED=" << seed << std::endl;
        }
    }

    [[nodiscard]] bool time_left() const {
        return SteadyClock::now() < m_end and not HasFailure();
    }

    /// Run \p body on \p count threads until the time is up.
    template <typename Body> void on_threads(int count, const Body& body) {
        std::vector<std::thread> threads;
        threads.reserve(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i) {
            threads.emplace_back([this, i, &body] {
                Random random(seed + static_cast<std::uint64_t>(i));
                while (time_left()) {
                    body(random);
                }
            });
        }
        for (auto& thread : threads) {
            thread.join();
        }
    }

    std::chrono::milliseconds budget;
    std::uint64_t seed;
    Watchdog watchdog;

private:
    ::testing::ScopedTrace m_trace;
    SteadyClock::time_point m_end;
};

// ---------------------------------------------------------------------------------------------------------------
// On the fake kernel
// ---------------------------------------------------------------------------------------------------------------

/// Random operations, compared with a model of what each timer has to do
class TimerModelTest : public TimerStressTest {
protected:
    void TearDown() override {
        kernel.run_freely();
    }

    struct Slot {
        std::unique_ptr<Timer> timer;
        std::optional<int> callback; // id of the callback the timer has
        bool armed{false};
        bool calendar{false};
        nanoseconds deadline{0};
        nanoseconds period{0};
        int arm_id{0};
        int armed_in_round{0};
        int fired{0}; // since it was armed
    };

    [[nodiscard]] nanoseconds now(const Slot& slot) const {
        return slot.calendar ? nanoseconds(kernel.system_time().time_since_epoch()) : kernel.steady_time();
    }

    Timer::Callback new_callback(std::size_t index) {
        const int id = ++last_id;
        slots.at(index).callback = id;
        return [this, index, id] { on_fire(index, id); };
    }

    void on_fire(std::size_t index, int callback_id) {
        auto& slot = slots.at(index);
        ASSERT_NE(slot.timer, nullptr) << "the callback of a destroyed timer ran";
        ASSERT_TRUE(slot.armed) << "the callback of a stopped timer ran";
        ASSERT_EQ(slot.callback, callback_id) << "a replaced callback ran";
        ASSERT_NE(slot.armed_in_round, round) << "a timer armed by a callback ran in the same round";
        const auto overdue = round_start.at(slot.calendar ? 1 : 0) - slot.deadline;
        ASSERT_GE(overdue, 0ns) << "a timer fired early";
        ASSERT_LE(overdue, last_overdue) << "a timer fired before a more overdue one";
        last_overdue = overdue;
        ++slot.fired;
        if (slot.period > 0ns) {
            slot.deadline += slot.period;
            if (slot.deadline <= now(slot)) {
                slot.deadline = now(slot) + slot.period;
            }
        } else {
            slot.armed = false;
        }
        ASSERT_EQ(slot.timer->is_running(), slot.armed);

        if (random.one_in(4)) {
            // a callback that takes its time
            kernel.advance(std::chrono::milliseconds(random.between(1, 30)));
        }
        for (int i = random.between(0, 3); i > 0; --i) {
            random_operation(random.one_in(2) ? index : random_index());
        }
    }

    std::size_t random_index() {
        return static_cast<std::size_t>(random.between(0, static_cast<int>(slots.size()) - 1));
    }

    void random_operation(std::size_t index) {
        auto& slot = slots.at(index);
        if (slot.timer == nullptr) {
            const auto callback = random.one_in(2) ? new_callback(index) : Timer::Callback{};
            slot.timer = std::make_unique<Timer>(&thread, callback);
            return;
        }

        const auto operation = random.between(0, 7);
        if (operation == 0) {
            slot.timer.reset();
            slot = Slot{};
            return;
        }
        if (operation == 1) {
            random.one_in(2) ? slot.timer->stop() : slot.timer->stop_and_wait();
            slot.armed = false;
            return;
        }

        // whole milliseconds, so that many deadlines coincide
        const auto delay = std::chrono::milliseconds(random.between(-2, 20));
        auto callback = random.one_in(2) ? new_callback(index) : Timer::Callback{};
        const bool replace = callback != nullptr;
        slot.calendar = operation == 2 or operation == 3;
        slot.period = 0ns;
        slot.deadline = now(slot) + delay;
        slot.armed = slot.callback.has_value();
        slot.arm_id = ++last_id;
        slot.armed_in_round = round;
        slot.fired = 0;
        if (slot.calendar) {
            const auto time = kernel.system_time() + delay;
            replace ? slot.timer->at(std::move(callback), time) : slot.timer->at(time);
        } else if (operation == 4 or operation == 5) {
            slot.period = delay;
            slot.armed = slot.armed and delay > 0ms;
            replace ? slot.timer->interval(std::move(callback), delay) : slot.timer->interval(delay);
        } else {
            replace ? slot.timer->timeout(std::move(callback), delay) : slot.timer->timeout(delay);
        }
    }

    void run_due_and_compare() {
        struct Due {
            std::size_t index;
            int arm_id;
            int fired;
        };
        std::vector<Due> due;
        for (std::size_t i = 0; i < slots.size(); ++i) {
            if (slots[i].armed and slots[i].deadline <= now(slots[i])) {
                due.push_back({i, slots[i].arm_id, slots[i].fired});
            }
        }

        ++round;
        round_start = {kernel.steady_time(), nanoseconds(kernel.system_time().time_since_epoch())};
        last_overdue = nanoseconds::max();
        kernel.run_due();

        for (const auto& [index, arm_id, fired] : due) {
            const auto& slot = slots[index];
            if (slot.armed and slot.arm_id == arm_id) {
                EXPECT_EQ(slot.fired, fired + 1) << "a due timer did not fire once";
            }
        }
        compare();
    }

    void compare() {
        std::optional<nanoseconds> earliest;
        for (const auto& slot : slots) {
            if (slot.timer != nullptr) {
                ASSERT_EQ(slot.timer->is_running(), slot.armed);
            }
            if (slot.armed) {
                const auto wait = std::max(slot.deadline - now(slot), 0ns);
                earliest = std::min(earliest.value_or(wait), wait);
            }
        }
        ASSERT_EQ(kernel.time_until_next(), earliest);
    }

    Random random{seed};
    FakeKernel kernel;
    TimerThread thread;
    std::array<Slot, 12> slots;
    int last_id{0};
    int round{0};
    std::array<nanoseconds, 2> round_start{};
    nanoseconds last_overdue{0};
};

TEST_F(TimerModelTest, random_operations_match_the_model) {
    while (time_left()) {
        for (int i = random.between(0, 6); i > 0; --i) {
            random_operation(random_index());
        }
        compare();
        kernel.advance(std::chrono::milliseconds(random.between(0, 15)));
        if (random.one_in(5)) {
            kernel.shift_system_time(std::chrono::milliseconds(random.between(-30, 30)));
        }
        run_due_and_compare();
    }
    for (auto& slot : slots) {
        slot = Slot{};
    }
}

TEST_F(TimerStressTest, no_change_of_the_system_time_is_missed) {
    FakeKernel kernel;
    kernel.run_freely();
    TimerThread thread;
    on_threads(4, [&](Random& random) {
        std::promise<void> fired;
        Timer timer(&thread);
        Timer other(&thread);
        other.at([] {}, kernel.system_time() + 1h);
        timer.at([&fired] { fired.set_value(); }, kernel.system_time() + std::chrono::seconds(random.between(0, 60)));
        if (random.one_in(2)) {
            std::this_thread::sleep_for(random.short_delay());
        }
        if (random.one_in(4)) {
            kernel.shift_system_time(-10s);
        }
        kernel.shift_system_time(80s);
        fired.get_future().wait();
    });
}

// ---------------------------------------------------------------------------------------------------------------
// Many threads, with timers that share a thread and timers that have one of their own
// ---------------------------------------------------------------------------------------------------------------

class TimerOnThreadStressTest : public TimerStressTest, public ::testing::WithParamInterface<bool> {
protected:
    [[nodiscard]] TimerThread* thread() const {
        return shared_thread.get();
    }

    std::unique_ptr<TimerThread> shared_thread = GetParam() ? std::make_unique<TimerThread>() : nullptr;
};

INSTANTIATE_TEST_SUITE_P(, TimerOnThreadStressTest, ::testing::Bool(),
                         [](const auto& test) { return std::string(test.param ? "shared_thread" : "own_thread"); });

// Once stop_and_wait or the destructor returns, no callback may run and nothing it captured may be left.
TEST_P(TimerOnThreadStressTest, nothing_of_a_callback_is_left_after_stop_and_wait_or_the_destructor) {
    struct Data {
        // not atomic, so that the sanitizers check that the callbacks are finished
        bool closed{false};
        int runs{0};
    };
    std::atomic<int> running{0};
    std::atomic<int> fired{0};

    on_threads(6, [&](Random& random) {
        auto data = std::make_shared<Data>();
        const std::weak_ptr<Data> leftover = data;
        auto timer = std::make_unique<Timer>(thread());
        const auto new_callback = [&] {
            return [&, data, timer = timer.get(), rearm = random.one_in(2), delay = random.short_delay()] {
                const int others = running.fetch_add(1);
                EXPECT_TRUE(others == 0 or thread() == nullptr) << "two callbacks of one thread ran at the same time";
                EXPECT_FALSE(data->closed) << "a callback ran after its timer was stopped";
                ++data->runs;
                ++fired;
                if (rearm) {
                    timer->timeout(delay);
                }
                --running;
            };
        };
        timer->interval(new_callback(), random.short_delay() + 1us);

        for (int i = random.between(0, 4); i > 0; --i) {
            std::this_thread::sleep_for(random.short_delay());
            if (random.one_in(3)) {
                timer->stop();
            } else if (random.one_in(2)) {
                timer->stop_and_wait();
                EXPECT_FALSE(timer->is_running()) << "the timer was armed after stop_and_wait";
                data->closed = true;
                std::this_thread::sleep_for(random.short_delay());
                data->closed = false;
            }
            if (random.one_in(2)) {
                timer->timeout(new_callback(), random.short_delay());
            } else {
                timer->timeout(random.short_delay());
            }
        }

        timer.reset();
        data->closed = true;
        data.reset();
        EXPECT_TRUE(leftover.expired()) << "a copy of the callback outlived its timer";
    });

    EXPECT_GT(fired, 0);
}

// Arming has to wake the thread, whatever else goes on at the same time. A lost wakeup shows as a deadlock.
TEST_P(TimerOnThreadStressTest, every_armed_timer_fires_and_none_fires_early) {
    on_threads(8, [&](Random& random) {
        std::promise<SteadyClock::time_point> fired;
        Timer timer(thread());
        Timer distant(thread());
        distant.timeout([] {}, 1h);
        const auto delay = random.short_delay();
        const auto deadline = SteadyClock::now() + delay;
        timer.timeout([&fired] { fired.set_value(SteadyClock::now()); }, delay);
        if (random.one_in(2)) {
            distant.stop();
        }
        EXPECT_GE(fired.get_future().get(), deadline);
    });
}

// Two threads arm a timer each while the timer thread has nothing else to do, so that no later call makes up for a
// lost wakeup.
TEST_F(TimerStressTest, two_timers_armed_at_once_both_wake_an_idle_thread) {
    TimerThread thread;
    Timer distant(&thread);
    std::atomic<bool> arm_distant{false};
    std::atomic<bool> finished{false};
    std::thread partner([&] {
        while (not finished) {
            if (arm_distant) {
                distant.timeout([] {}, 1h);
                arm_distant = false;
            }
        }
    });

    Random random(seed);
    while (time_left()) {
        std::promise<void> fired;
        Timer timer(&thread);
        arm_distant = true;
        for (std::atomic<int> spin{random.between(0, 2000)}; spin > 0; --spin) {
        }
        timer.timeout([&fired] { fired.set_value(); }, 0ms);
        fired.get_future().wait();
        while (arm_distant) {
            std::this_thread::yield();
        }
        distant.stop();
    }

    finished = true;
    partner.join();
}

TEST_P(TimerOnThreadStressTest, timers_used_by_many_threads_stay_usable) {
    std::array<std::unique_ptr<Timer>, 3> timers;
    for (auto& timer : timers) {
        timer = std::make_unique<Timer>(thread(), [] {});
    }

    on_threads(8, [&](Random& random) {
        auto& timer = *timers.at(static_cast<std::size_t>(random.between(0, 2)));
        switch (random.between(0, 7)) {
        case 0:
            timer.stop();
            break;
        case 1:
            timer.stop_and_wait();
            break;
        case 2:
            timer.interval(random.short_delay() + 1us);
            break;
        case 3:
            timer.timeout(random.short_delay());
            break;
        case 4:
            timer.timeout([data = std::make_shared<int>(1)] { ++*data; }, random.short_delay());
            break;
        case 5:
            timer.at([&timer] { timer.stop_and_wait(); }, std::chrono::system_clock::now());
            break;
        case 6:
            timer.timeout([&timer] { timer.timeout([] {}, 0ms); }, 0ms);
            break;
        default:
            (void)timer.is_running();
            break;
        }
    });

    for (auto& timer : timers) {
        timer->stop_and_wait();
    }
    for (auto& timer : timers) {
        EXPECT_FALSE(timer->is_running());
        std::promise<void> fired;
        timer->timeout([&fired] { fired.set_value(); }, 1ms);
        fired.get_future().wait();
        timer->stop_and_wait();
    }
}

// What a callback captured takes a lock when it is released, while another thread uses the timers with that lock held.
TEST_P(TimerOnThreadStressTest, callbacks_are_released_without_a_lock_of_the_timer) {
    std::mutex mutex;
    Timer other(thread());
    Timer timer(thread());
    const auto captured = [&] {
        return std::shared_ptr<void>(nullptr, [&](void*) {
            timer.stop();
            const std::lock_guard lock(mutex);
            other.timeout(100us);
        });
    };
    std::atomic<bool> finished{false};
    std::thread user([&] {
        while (not finished) {
            const std::lock_guard lock(mutex);
            (void)timer.is_running();
            timer.stop();
            other.timeout([] {}, 50us);
            timer.timeout(0us);
        }
    });

    Random random(seed);
    while (time_left()) {
        if (random.one_in(4)) {
            timer.interval([&timer, captured = captured()] { timer.timeout([] {}, 0us); }, 1us);
        } else {
            timer.timeout([captured = captured()] {}, 0us);
        }
        if (random.one_in(5)) {
            timer.stop_and_wait();
        }
    }
    finished = true;
    user.join();
    timer.timeout([] {}, 1h); // releases the last captured lock user while the mutex still exists
    timer.stop_and_wait();
}

// Callbacks destroy timers of the same thread, their own included, while other threads arm further ones.
TEST_F(TimerStressTest, callbacks_destroy_timers_of_their_own_thread) {
    TimerThread thread;
    on_threads(4, [&](Random& random) {
        // The callback that comes first destroys all timers of the group.
        std::vector<std::unique_ptr<Timer>> group;
        std::promise<void> destroyed;
        for (int i = random.between(1, 6); i > 0; --i) {
            group.push_back(std::make_unique<Timer>(&thread, [&group, &destroyed] {
                group.clear();
                destroyed.set_value();
            }));
        }
        // Armed by a callback, so that none of them fires before all are armed
        Timer start(&thread);
        start.timeout(
            [&group, delay = random.short_delay()] {
                for (auto& timer : group) {
                    timer->timeout(delay);
                }
            },
            0ms);
        destroyed.get_future().wait();
    });
}

// The time per timer may not grow with their number: a loop over all timers for each one takes minutes here.
TEST_F(TimerStressTest, many_timers_due_at_once_all_fire) {
    constexpr int COUNT = 50'000;
    TimerThread thread;
    std::atomic<int> fired{0};
    std::promise<void> all_fired;
    std::vector<std::unique_ptr<Timer>> timers;
    timers.reserve(COUNT);
    for (int i = 0; i < COUNT; ++i) {
        timers.push_back(std::make_unique<Timer>(&thread, [&] {
            if (++fired == COUNT) {
                all_fired.set_value();
            }
        }));
    }
    Timer start(&thread);
    start.timeout(
        [&timers] {
            for (auto& timer : timers) {
                timer->timeout(0ms);
            }
        },
        0ms);
    all_fired.get_future().wait();
}

// ---------------------------------------------------------------------------------------------------------------
// Timer threads that come and go
// ---------------------------------------------------------------------------------------------------------------

std::ptrdiff_t entries_of(const char* directory) {
    return std::distance(std::filesystem::directory_iterator(directory), std::filesystem::directory_iterator());
}

// Detached threads need a moment to end.
void expect_entries(const char* directory, std::ptrdiff_t expected) {
    for (int i = 0; i < 500 and entries_of(directory) > expected; ++i) {
        std::this_thread::sleep_for(10ms);
    }
    EXPECT_LE(entries_of(directory), expected) << "leaked entries of " << directory;
}

TEST_F(TimerStressTest, timers_that_come_and_go_leak_neither_threads_nor_descriptors) {
    const auto threads = entries_of("/proc/self/task");
    const auto descriptors = entries_of("/proc/self/fd");

    on_threads(4, [](Random& random) {
        auto timer = std::make_unique<Timer>();
        if (random.one_in(2)) {
            // destroyed by its own callback, which leaves the thread detached
            std::promise<void> destroyed;
            timer->timeout(
                [&timer, &destroyed] {
                    timer.reset();
                    destroyed.set_value();
                },
                random.short_delay());
            destroyed.get_future().wait();
        } else {
            timer->interval([&timer = *timer] { timer.timeout(0ms); }, 1us);
            std::this_thread::sleep_for(random.short_delay());
        }
    });

    expect_entries("/proc/self/task", threads);
    expect_entries("/proc/self/fd", descriptors);
}

// Arming sets the alarm that also ends the thread.
TEST_F(TimerStressTest, a_thread_ends_while_its_timers_are_still_used) {
    Random random(seed);
    while (time_left()) {
        auto thread = std::make_unique<TimerThread>();
        Timer timer(thread.get(), [] {});
        std::atomic<bool> finished{false};
        std::thread user([&] {
            while (not finished) {
                timer.timeout(1h);
            }
        });
        std::this_thread::sleep_for(random.short_delay());
        thread.reset();
        finished = true;
        user.join();
    }
}

TEST_F(TimerStressTest, running_out_of_descriptors_is_reported_and_leaks_nothing) {
    const auto descriptors = entries_of("/proc/self/fd");
    rlimit original{};
    ASSERT_EQ(::getrlimit(RLIMIT_NOFILE, &original), 0);
    // descriptors are numbered from the lowest free one, so this leaves room for exactly `room` more
    const int next = ::dup(0);
    ::close(next);

    for (int room = 0; room <= 3; ++room) {
        rlimit limited = original;
        limited.rlim_cur = static_cast<rlim_t>(next + room);
        ASSERT_EQ(::setrlimit(RLIMIT_NOFILE, &limited), 0);
        bool works = false;
        try {
            const Timer timer;
            works = true;
        } catch (const std::system_error& error) {
            EXPECT_EQ(error.code(), std::errc::too_many_files_open);
        }
        ASSERT_EQ(::setrlimit(RLIMIT_NOFILE, &original), 0);
        EXPECT_EQ(works, room >= 2) << room;
    }

    EXPECT_EQ(entries_of("/proc/self/fd"), descriptors);
}

TEST_F(TimerStressTest, signals_do_not_disturb_the_thread) {
    struct sigaction interrupt {};
    interrupt.sa_handler = [](int) {};
    struct sigaction previous {};
    ASSERT_EQ(::sigaction(SIGUSR1, &interrupt, &previous), 0);
    {
        TimerThread thread;
        std::promise<pthread_t> handle;
        Timer timer(&thread);
        timer.timeout([&handle] { handle.set_value(::pthread_self()); }, 0ms);
        const auto timer_thread = handle.get_future().get();

        on_threads(3, [&](Random& random) {
            std::promise<SteadyClock::time_point> fired;
            Timer other(&thread);
            const auto delay = random.short_delay();
            const auto deadline = SteadyClock::now() + delay;
            other.timeout([&fired] { fired.set_value(SteadyClock::now()); }, delay);
            for (int i = 0; i < 5; ++i) {
                ::pthread_kill(timer_thread, SIGUSR1);
            }
            EXPECT_GE(fired.get_future().get(), deadline);
        });
    }
    ::sigaction(SIGUSR1, &previous, nullptr);
}

TEST_F(TimerStressTest, an_interval_is_never_ahead_of_its_period) {
    constexpr auto PERIOD = 100us;
    std::atomic<int> runs{0};
    const auto start = SteadyClock::now();
    Timer timer;
    timer.interval([&] { EXPECT_GE(SteadyClock::now(), start + ++runs * PERIOD); }, PERIOD);
    while (time_left()) {
        std::this_thread::sleep_for(1ms);
    }
    timer.stop_and_wait();
    EXPECT_GT(runs, 0);
}

} // namespace
} // namespace libtimer
