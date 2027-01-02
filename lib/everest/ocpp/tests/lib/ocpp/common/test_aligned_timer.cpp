// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <everest/timer/timer.hpp>
#include <ocpp/common/aligned_timer.hpp>

namespace ocpp {
namespace {

using namespace std::chrono_literals;
using everest::lib::timer::TimerThread;
using std::chrono::system_clock;

class ClockAlignedTimerTest : public ::testing::Test {
protected:
    /// Waits until the timer thread has finished the callbacks that are due at \p time_point
    void finish_runs_until(const system_clock::time_point time_point) {
        std::promise<void> done;
        everest::lib::timer::Timer barrier(&thread, [&done] { done.set_value(); });
        barrier.at(time_point + 1ms);
        done.get_future().wait();
    }

    std::atomic<int> runs{0};
    TimerThread thread;
    ClockAlignedTimer timer{&thread};
};

TEST_F(ClockAlignedTimerTest, the_first_run_is_at_the_next_multiple_of_the_interval) {
    const auto start_point = system_clock::now() - 90min;

    EXPECT_EQ(timer.interval_starting_from([] {}, 1h, start_point), start_point + 2h);
}

TEST_F(ClockAlignedTimerTest, the_first_run_is_not_before_the_start_point) {
    const auto start_point = system_clock::now() + 90min;

    EXPECT_EQ(timer.interval_starting_from([] {}, 1h, start_point), start_point);
}

TEST_F(ClockAlignedTimerTest, runs_every_interval) {
    const auto start_point = system_clock::now() + 100ms;
    std::promise<void> second_run;
    std::vector<system_clock::time_point> times;
    timer.interval_starting_from(
        [&] {
            times.push_back(system_clock::now());
            if (times.size() == 2) {
                timer.stop();
                second_run.set_value();
            }
        },
        1s, start_point);

    ASSERT_EQ(second_run.get_future().wait_for(30s), std::future_status::ready);

    EXPECT_GE(times.at(0), start_point);
    EXPECT_GE(times.at(1), start_point + 1s);
}

TEST_F(ClockAlignedTimerTest, an_interval_of_zero_stops_the_timer) {
    const auto start_point = system_clock::now() + 200ms;
    timer.interval_starting_from([this] { ++runs; }, 1h, start_point);

    timer.interval_starting_from([this] { ++runs; }, 0s, start_point);

    finish_runs_until(start_point);
    EXPECT_EQ(runs, 0);
}

TEST_F(ClockAlignedTimerTest, stays_stopped_when_it_is_stopped_during_a_run) {
    const auto start_point = system_clock::now() + 50ms;
    timer.interval_starting_from(
        [this] {
            ++runs;
            timer.stop();
        },
        1s, start_point);

    finish_runs_until(start_point + 1s);

    EXPECT_EQ(runs, 1);
}

TEST_F(ClockAlignedTimerTest, a_callback_that_is_replaced_during_its_run_finishes_and_does_not_run_again) {
    const auto start_point = system_clock::now() + 50ms;
    const auto next_start_point = start_point + 200ms;
    std::atomic<int> next_runs{0};
    std::atomic<bool> captures_alive{false};
    auto capture = std::make_shared<int>(0);
    const std::weak_ptr<int> observer = capture;
    timer.interval_starting_from(
        [this, capture = std::move(capture), observer, next_start_point, &next_runs, &captures_alive] {
            ++runs;
            // Copied, since a callback that is destroyed takes its captures along
            const auto local_observer = observer;
            auto& local_captures_alive = captures_alive;
            timer.interval_starting_from([&next_runs] { ++next_runs; }, 1h, next_start_point);
            local_captures_alive = not local_observer.expired();
        },
        1s, start_point);

    finish_runs_until(start_point + 1s);

    EXPECT_TRUE(captures_alive);
    EXPECT_TRUE(observer.expired());
    EXPECT_EQ(runs, 1);
    EXPECT_EQ(next_runs, 1);
}

TEST_F(ClockAlignedTimerTest, the_destructor_waits_for_a_run_and_keeps_its_captures_until_then) {
    auto timer = std::make_unique<ClockAlignedTimer>(&thread);
    std::promise<void> entered;
    bool captures_alive = false;
    auto capture = std::make_shared<int>(0);
    const std::weak_ptr<int> observer = capture;
    timer->interval_starting_from(
        [capture = std::move(capture), &observer, &entered, &captures_alive] {
            const auto& local_observer = observer;
            auto& local_captures_alive = captures_alive;
            entered.set_value();
            std::this_thread::sleep_for(100ms);
            local_captures_alive = not local_observer.expired();
        },
        1h, system_clock::now() + 10ms);
    entered.get_future().wait();

    timer.reset();

    EXPECT_TRUE(captures_alive);
    EXPECT_TRUE(observer.expired());
}

} // namespace
} // namespace ocpp
