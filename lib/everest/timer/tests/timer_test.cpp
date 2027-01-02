// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

// What a timer does and when, with the time in the hands of the test.

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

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
using std::chrono::system_clock;

class TimerTest : public ::testing::Test {
protected:
    void TearDown() override {
        kernel.run_freely();
    }

    void advance(nanoseconds step) {
        kernel.advance(step);
        kernel.run_due();
    }

    const Watchdog watchdog{30s};
    FakeKernel kernel;
    TimerThread thread;
    int fired{0};
    std::function<void()> count = [this] { ++fired; };
};

TEST_F(TimerTest, timeout_fires_once_its_delay_has_passed) {
    Timer timer(&thread);
    timer.timeout(count, 10ms);

    advance(10ms - 1ns);
    EXPECT_EQ(fired, 0);
    EXPECT_TRUE(timer.is_running());
    advance(1ns);
    EXPECT_EQ(fired, 1);
    EXPECT_FALSE(timer.is_running());
    advance(1h);
    EXPECT_EQ(fired, 1);
}

TEST_F(TimerTest, at_fires_at_its_time_point) {
    Timer timer(&thread);
    timer.at(count, kernel.system_time() + 5s);

    advance(4s);
    EXPECT_EQ(fired, 0);
    EXPECT_TRUE(timer.is_running());
    advance(1s);
    EXPECT_EQ(fired, 1);
    EXPECT_FALSE(timer.is_running());
}

TEST_F(TimerTest, at_follows_the_system_time_when_that_is_set) {
    Timer timer(&thread);
    timer.at(count, kernel.system_time() + 1h);

    kernel.shift_system_time(59min);
    kernel.run_due();
    EXPECT_EQ(fired, 0);
    kernel.shift_system_time(-10h);
    advance(1h);
    EXPECT_EQ(fired, 0);
    kernel.shift_system_time(9h);
    kernel.run_due();
    EXPECT_EQ(fired, 0);
    kernel.shift_system_time(1min);
    kernel.run_due();
    EXPECT_EQ(fired, 1);
}

TEST_F(TimerTest, delays_and_periods_do_not_follow_the_system_time) {
    Timer once(&thread, count);
    Timer periodic(&thread, count);
    once.timeout(1h);
    periodic.interval(1h);

    kernel.shift_system_time(1000h);
    kernel.run_due();
    EXPECT_EQ(fired, 0);
    kernel.shift_system_time(-2000h);
    advance(1h);
    EXPECT_EQ(fired, 2);
}

TEST_F(TimerTest, interval_fires_every_period_without_drift) {
    Timer timer(&thread);
    timer.interval(count, 10ms);

    advance(10ms);
    EXPECT_EQ(fired, 1);
    advance(15ms);
    EXPECT_EQ(fired, 2);
    advance(5ms);
    EXPECT_EQ(fired, 3);
    EXPECT_TRUE(timer.is_running());
}

TEST_F(TimerTest, interval_skips_the_periods_it_missed) {
    Timer timer(&thread);
    timer.interval(count, 10ms);

    advance(35ms);
    EXPECT_EQ(fired, 1);
    advance(9ms);
    EXPECT_EQ(fired, 1);
    advance(1ms);
    EXPECT_EQ(fired, 2);
}

TEST_F(TimerTest, an_interval_delayed_by_another_callback_waits_a_full_period_afterwards) {
    Timer slow(&thread);
    Timer periodic(&thread);
    slow.timeout([this] { kernel.advance(100ms); }, 9ms);
    periodic.interval(count, 10ms);

    advance(10ms);

    EXPECT_EQ(fired, 1);
    EXPECT_EQ(kernel.time_until_next(), 10ms);
}

TEST_F(TimerTest, a_zero_or_negative_interval_stops_the_timer_and_keeps_the_callback) {
    Timer timer(&thread);
    for (const auto period : {0ns, -1ns, nanoseconds::min()}) {
        timer.interval(10ms);
        timer.interval(count, period);
        EXPECT_FALSE(timer.is_running());
    }

    timer.timeout(1ms);
    advance(1ms);
    EXPECT_EQ(fired, 1);
}

TEST_F(TimerTest, stop_cancels_a_wait_that_is_already_due) {
    Timer timer(&thread);
    timer.timeout(count, 1ms);
    kernel.advance(1ms);

    timer.stop();
    kernel.run_due();

    EXPECT_EQ(fired, 0);
    EXPECT_FALSE(timer.is_running());
    EXPECT_EQ(kernel.time_until_next(), std::nullopt);
}

TEST_F(TimerTest, destroying_a_timer_cancels_its_wait) {
    std::make_unique<Timer>(&thread)->timeout(count, 1ms);

    EXPECT_EQ(kernel.time_until_next(), std::nullopt);
    advance(1ms);
    EXPECT_EQ(fired, 0);
}

TEST_F(TimerTest, the_thread_sleeps_until_the_earliest_deadline_of_either_clock) {
    Timer delay(&thread, count);
    Timer calendar(&thread, count);
    EXPECT_EQ(kernel.time_until_next(), std::nullopt);

    delay.timeout(5s);
    EXPECT_EQ(kernel.time_until_next(), 5s);
    calendar.at(kernel.system_time() + 2s);
    EXPECT_EQ(kernel.time_until_next(), 2s);
    advance(2s);
    EXPECT_EQ(kernel.time_until_next(), 3s);
    delay.timeout(1s);
    EXPECT_EQ(kernel.time_until_next(), 1s);
    // changing from one clock to the other
    delay.at(kernel.system_time() + 7s);
    EXPECT_EQ(kernel.time_until_next(), 7s);
}

TEST_F(TimerTest, the_most_overdue_timer_fires_first_and_the_one_armed_first_on_a_tie) {
    std::vector<int> calls;
    std::vector<std::unique_ptr<Timer>> timers;
    const auto add = [&](int name) {
        return timers.emplace_back(std::make_unique<Timer>(&thread, [&calls, name] { calls.push_back(name); })).get();
    };
    add(5)->timeout(1s);
    add(3)->timeout(3s);
    add(4)->at(kernel.system_time() + 2s);
    add(2)->at(kernel.system_time() + 4s);
    add(1)->timeout(5s);
    add(6)->timeout(1s);

    advance(10s);

    EXPECT_EQ(calls, (std::vector<int>{5, 6, 4, 3, 2, 1}));
}

TEST_F(TimerTest, what_a_callback_arms_waits_until_the_others_had_their_turn) {
    std::vector<int> calls;
    Timer eager(&thread);
    Timer other(&thread);
    eager.timeout(
        [&] {
            calls.push_back(1);
            eager.timeout(-1h);
        },
        0ms);
    other.timeout([&] { calls.push_back(2); }, 0ms);

    kernel.run_due();
    kernel.run_due();

    EXPECT_EQ(calls, (std::vector<int>{1, 2, 1}));
}

TEST_F(TimerTest, a_callback_may_stop_or_rearm_another_due_timer) {
    Timer first(&thread);
    Timer stopped(&thread);
    Timer rearmed(&thread);
    int fresh = 0;
    first.timeout(
        [&] {
            stopped.stop();
            rearmed.timeout([&fresh] { ++fresh; }, 1h);
        },
        1ms);
    stopped.timeout(count, 2ms);
    rearmed.timeout(count, 2ms);

    advance(2ms);
    EXPECT_EQ(fired, 0);
    EXPECT_TRUE(rearmed.is_running());
    advance(1h);
    EXPECT_EQ(fired, 0);
    EXPECT_EQ(fresh, 1);
}

TEST_F(TimerTest, a_callback_may_destroy_another_due_timer) {
    Timer first(&thread);
    auto second = std::make_unique<Timer>(&thread);
    first.timeout([&second] { second.reset(); }, 1ms);
    second->timeout(count, 2ms);

    advance(2ms);

    EXPECT_EQ(fired, 0);
}

TEST_F(TimerTest, a_callback_may_rearm_its_own_timer) {
    Timer timer(&thread);
    timer.timeout(
        [&] {
            ++fired;
            timer.interval(10ms);
        },
        1ms);

    advance(1ms);
    EXPECT_EQ(fired, 1);
    EXPECT_TRUE(timer.is_running());
    advance(10ms);
    EXPECT_EQ(fired, 2);
}

TEST_F(TimerTest, a_callback_may_stop_its_own_interval) {
    Timer timer(&thread);
    timer.interval(
        [&] {
            EXPECT_TRUE(timer.is_running());
            ++fired;
            timer.stop();
        },
        1ms);

    advance(1ms);
    advance(1ms);

    EXPECT_EQ(fired, 1);
    EXPECT_FALSE(timer.is_running());
}

TEST_F(TimerTest, arming_without_a_callback_reuses_the_previous_one) {
    Timer timer(&thread, count);
    timer.timeout(1ms);
    advance(1ms);
    EXPECT_EQ(fired, 1);
    timer.at(kernel.system_time() + 1ms);
    advance(1ms);
    EXPECT_EQ(fired, 2);
    timer.interval(1ms);
    advance(1ms);
    EXPECT_EQ(fired, 3);
}

TEST_F(TimerTest, a_timer_without_a_callback_stays_stopped) {
    Timer timer(&thread);
    timer.timeout(1ms);
    EXPECT_FALSE(timer.is_running());

    timer.timeout(count, 1ms);
    EXPECT_TRUE(timer.is_running());
    timer.timeout(nullptr, 1ms);
    EXPECT_FALSE(timer.is_running());
    EXPECT_EQ(kernel.time_until_next(), std::nullopt);
}

TEST_F(TimerTest, a_callback_keeps_its_state_from_run_to_run) {
    Timer timer(&thread);
    timer.interval([this, runs = 0]() mutable { fired = ++runs; }, 1ms);

    for (int i = 0; i < 3; ++i) {
        advance(1ms);
    }

    EXPECT_EQ(fired, 3);
}

TEST_F(TimerTest, the_longest_delays_never_expire) {
    Timer timer(&thread, count);
    const auto expect_waiting = [&] {
        advance(1h);
        EXPECT_EQ(fired, 0);
        EXPECT_TRUE(timer.is_running());
    };

    timer.timeout(nanoseconds::max());
    expect_waiting();
    timer.interval(nanoseconds::max());
    expect_waiting();
    timer.at(system_clock::time_point::max());
    expect_waiting();
}

TEST_F(TimerTest, delays_and_periods_are_limited_to_100_years) {
    constexpr nanoseconds LIMIT = std::chrono::hours(100 * 365 * 24);
    Timer once(&thread, count);
    Timer periodic(&thread, count);
    once.timeout(nanoseconds::max());
    periodic.interval(nanoseconds::max());

    advance(LIMIT - 1ns);
    EXPECT_EQ(fired, 0);
    advance(1ns);
    EXPECT_EQ(fired, 2);
    EXPECT_FALSE(once.is_running());
    EXPECT_EQ(kernel.time_until_next(), LIMIT);
}

TEST_F(TimerTest, times_in_the_past_expire_at_once) {
    Timer timer(&thread, count);
    int expected = 0;
    for (const auto delay : {0ns, -1ns, nanoseconds::min()}) {
        timer.timeout(delay);
        kernel.run_due();
        EXPECT_EQ(fired, ++expected);
    }
    for (const auto time : {kernel.system_time(), system_clock::time_point{}, system_clock::time_point::min()}) {
        timer.at(time);
        kernel.run_due();
        EXPECT_EQ(fired, ++expected);
    }
}

/// Runs \p use when the last copy of what it returns is released.
std::shared_ptr<void> on_release(std::function<void()> use) {
    return {nullptr, [use = std::move(use)](void*) { use(); }};
}

// These deadlock when the timer releases a callback under its lock.
TEST_F(TimerTest, what_a_callback_captured_may_use_the_timer_when_it_is_released) {
    int released = 0;
    {
        Timer timer(&thread);
        const auto callback = [&] {
            return [captured = on_release([&] {
                        ++released;
                        (void)timer.is_running();
                    })] {};
        };

        timer.timeout(callback(), 1s);
        timer.interval(callback(), 1s);
        EXPECT_EQ(released, 1);
        timer.at(callback(), kernel.system_time());
        EXPECT_EQ(released, 2);
        kernel.run_due();
        timer.timeout([] {}, 1s);
        EXPECT_EQ(released, 3);
        timer.timeout(callback(), 1s);
    }
    EXPECT_EQ(released, 4) << "not released by the destructor";
}

TEST_F(TimerTest, what_a_callback_captured_may_use_the_timer_when_the_callback_replaces_itself) {
    Timer timer(&thread);
    timer.timeout([&timer, captured = on_release([&timer] { timer.timeout(2s); })] { timer.timeout([] {}, 1s); }, 0s);

    kernel.run_due();

    EXPECT_EQ(kernel.time_until_next(), 2s);
}

} // namespace
} // namespace libtimer
