// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

// Interleavings of the timer thread with others, each forced once, in real time.

#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <everest/timer/timer.hpp>

#include "watchdog.hpp"

namespace libtimer {
namespace {

using namespace std::chrono_literals;
using everest::lib::timer::Timer;
using everest::lib::timer::TimerThread;

/// Long enough for another thread to reach the wait it is about to enter.
constexpr auto SETTLE_TIME = 50ms;

class TimerThreadTest : public ::testing::Test {
protected:
    const Watchdog watchdog{30s};
};

/// Runs with timers that share a thread and with timers that have one of their own.
class TimerOnThreadTest : public TimerThreadTest, public ::testing::WithParamInterface<bool> {
protected:
    [[nodiscard]] TimerThread* thread() const {
        return shared_thread.get();
    }

    std::unique_ptr<TimerThread> shared_thread = GetParam() ? std::make_unique<TimerThread>() : nullptr;
    std::unique_ptr<Timer> timer = std::make_unique<Timer>(thread());
};

INSTANTIATE_TEST_SUITE_P(, TimerOnThreadTest, ::testing::Bool(),
                         [](const auto& test) { return std::string(test.param ? "shared_thread" : "own_thread"); });

TEST_P(TimerOnThreadTest, every_way_of_arming_works_in_real_time) {
    const std::function<void(const Timer::Callback&)> ways[] = {
        [this](const auto& callback) { timer->timeout(callback, 1ms); },
        [this](const auto& callback) { timer->interval(callback, 1ms); },
        [this](const auto& callback) { timer->at(callback, std::chrono::system_clock::now() + 1ms); },
    };
    for (const auto& arm : ways) {
        std::promise<std::thread::id> fired;
        arm([&] {
            timer->stop();
            fired.set_value(std::this_thread::get_id());
        });
        EXPECT_NE(fired.get_future().get(), std::this_thread::get_id());
        timer->stop_and_wait();
    }
}

TEST_P(TimerOnThreadTest, an_earlier_deadline_wakes_the_thread) {
    std::promise<void> fired;
    timer->timeout([&fired] { fired.set_value(); }, 1h);
    std::this_thread::sleep_for(SETTLE_TIME);
    timer->timeout(1ms);
    fired.get_future().wait();
}

TEST_P(TimerOnThreadTest, only_the_waiting_calls_wait_for_a_running_callback) {
    std::mutex mutex;
    std::promise<void> entered;
    std::promise<void> second_fired;
    std::atomic<bool> finished{false};
    std::unique_lock lock(mutex);
    timer->timeout(
        [&] {
            entered.set_value();
            const std::lock_guard callback_lock(mutex);
            finished = true;
        },
        0ms);
    entered.get_future().wait();

    timer->stop();
    timer->timeout(1h);
    timer->interval(1h);
    timer->at(std::chrono::system_clock::now() + 1h);
    EXPECT_TRUE(timer->is_running());
    timer->timeout([&second_fired] { second_fired.set_value(); }, 0ms);
    {
        // its callback cannot have started on a shared thread, so there is nothing to wait for
        Timer other(thread(), [] {});
        other.timeout(1h);
        other.stop_and_wait();
        other.timeout(1h);
    }
    EXPECT_FALSE(finished);
    lock.unlock();

    // armed while the first callback ran
    second_fired.get_future().wait();
    EXPECT_TRUE(finished);
}

TEST_P(TimerOnThreadTest, stop_and_wait_waits_and_refuses_arming) {
    std::promise<void> entered;
    std::promise<void> leave;
    std::atomic<int> runs{0};
    std::atomic<bool> finished{false};
    timer->timeout(
        [&] {
            ++runs;
            entered.set_value();
            leave.get_future().wait();
            timer->timeout([&runs] { ++runs; }, 0ms);
            EXPECT_FALSE(timer->is_running());
            timer->stop_and_wait();
            timer->interval(1us);
            EXPECT_FALSE(timer->is_running());
            finished = true;
        },
        0ms);
    entered.get_future().wait();

    std::vector<std::thread> waiting;
    for (int i = 0; i < 3; ++i) {
        waiting.emplace_back([&] {
            timer->stop_and_wait();
            EXPECT_TRUE(finished);
            EXPECT_FALSE(timer->is_running());
        });
    }
    std::this_thread::sleep_for(SETTLE_TIME);
    leave.set_value();
    for (auto& thread : waiting) {
        thread.join();
    }
    EXPECT_EQ(runs, 1);

    std::promise<void> fired;
    timer->timeout([&fired] { fired.set_value(); }, 0ms);
    fired.get_future().wait();
}

TEST_P(TimerOnThreadTest, the_destructor_waits_and_refuses_arming) {
    std::promise<void> entered;
    std::atomic<bool> finished{false};
    auto* address = timer.get();
    timer->interval(
        [&, address] {
            entered.set_value();
            std::this_thread::sleep_for(SETTLE_TIME);
            address->timeout([] { ADD_FAILURE() << "armed during its destruction"; }, 0ms);
            finished = true;
        },
        1ms);
    entered.get_future().wait();

    timer.reset();

    EXPECT_TRUE(finished);
}

TEST_P(TimerOnThreadTest, stop_and_wait_also_waits_until_a_replaced_callback_is_released) {
    std::promise<void> entered;
    std::promise<void> leave;
    std::atomic<bool> released{false};
    std::shared_ptr<void> captured(nullptr, [&released](void*) {
        std::this_thread::sleep_for(SETTLE_TIME);
        released = true;
    });
    timer->timeout(
        [&entered, &leave, captured = std::move(captured)] {
            entered.set_value();
            leave.get_future().wait();
        },
        0ms);
    entered.get_future().wait();
    timer->timeout([] {}, 1h);
    EXPECT_FALSE(released);
    leave.set_value();

    timer->stop_and_wait();

    EXPECT_TRUE(released);
}

TEST_P(TimerOnThreadTest, stop_and_wait_from_the_callback_does_not_wait_for_itself) {
    std::atomic<int> runs{0};
    std::promise<void> done;
    timer->interval(
        [&] {
            timer->stop_and_wait();
            EXPECT_FALSE(timer->is_running());
            if (++runs < 3) {
                timer->interval(1us);
            } else {
                done.set_value();
            }
        },
        1us);
    done.get_future().wait();
    timer->stop_and_wait();
    EXPECT_EQ(runs, 3);
}

TEST_P(TimerOnThreadTest, a_callback_may_destroy_its_own_timer_and_keeps_its_captures) {
    std::promise<int> sum;
    timer->interval(
        [&, data = std::vector<int>(64, 1)] {
            timer.reset();
            int result = 0;
            for (const int value : data) {
                result += value;
            }
            sum.set_value(result);
        },
        1us);
    EXPECT_EQ(sum.get_future().get(), 64);
}

// As with shared_from_this: the callback keeps the owner of its timer alive.
TEST_P(TimerOnThreadTest, a_timer_may_die_with_the_last_copy_of_its_callback) {
    struct Session {
        std::unique_ptr<Timer> timer;
        std::promise<void> destroyed;
        ~Session() {
            timer.reset();
            destroyed.set_value();
        }
    };
    auto session = std::make_shared<Session>();
    auto destroyed = session->destroyed.get_future();
    session->timer = std::move(timer);
    std::promise<void> armed;
    session->timer->timeout(
        [session, may_run = armed.get_future().share()] {
            may_run.wait();
            session->timer->timeout([] {}, 1h);
        },
        0ms);
    session.reset();
    armed.set_value();
    destroyed.wait();
}

TEST_F(TimerThreadTest, a_callback_may_destroy_the_thread_after_which_no_timer_runs) {
    auto thread = std::make_unique<TimerThread>();
    std::atomic<bool> late{false};
    std::promise<void> destroyed;
    Timer second(thread.get(), [&late] { late = true; });
    Timer periodic(thread.get(), [&late] { late = true; });
    Timer first(thread.get(), [&] {
        // both due in the same round
        second.timeout(-1h);
        first.timeout(
            [&] {
                thread.reset();
                destroyed.set_value();
            },
            -2h);
    });
    first.timeout(0ms);
    destroyed.get_future().wait();
    periodic.interval(1us);
    std::this_thread::sleep_for(SETTLE_TIME);

    EXPECT_FALSE(late);
}

} // namespace
} // namespace libtimer
