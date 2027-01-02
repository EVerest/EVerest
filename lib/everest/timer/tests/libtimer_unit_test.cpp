// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <everest/timer.hpp>

namespace libtimer {
class LibTimerUnitTest : public ::testing::Test {
protected:
    void SetUp() override {
    }

    void TearDown() override {
    }
};

TEST_F(LibTimerUnitTest, just_an_example) {
    ASSERT_TRUE(1 == 1);
}

// Regression: callback re-arms its own timer; pre-fix destructor deadlocks here.
TEST_F(LibTimerUnitTest, destructor_does_not_deadlock_on_reentrant_callback) {
    std::atomic<bool> finished{false};
    std::atomic<int> fire_count{0};
    std::thread watchdog([&finished]() {
        for (int i = 0; i < 50; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (finished.load()) {
                return;
            }
        }
        ADD_FAILURE() << "Timer destructor deadlocked on re-entrant callback";
        finished.store(true);
    });

    {
        Everest::SteadyTimer timer;
        std::atomic<bool> in_callback{false};

        timer.interval(
            [&timer, &fire_count, &in_callback]() {
                in_callback.store(true);
                fire_count.fetch_add(1);
                // Sleep long enough for the main thread to enter ~Timer and start
                // blocking on the mutex before this callback calls stop().
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                timer.stop();
                in_callback.store(false);
            },
            std::chrono::milliseconds(1));

        while (!in_callback.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    finished.store(true);
    watchdog.join();
    EXPECT_GE(fire_count.load(), 1);
}

TEST_F(LibTimerUnitTest, dispatched_wait_keeps_its_callback_after_rearm) {
    boost::asio::io_context io_context;
    Everest::SteadyTimer timer(&io_context);
    boost::asio::basic_waitable_timer<date::utc_clock> first_handler(io_context);
    std::vector<int> callbacks;

    first_handler.expires_after(std::chrono::milliseconds(0));
    first_handler.async_wait([&](const boost::system::error_code& error) {
        ASSERT_FALSE(error);
        timer.timeout([&] { callbacks.push_back(2); }, std::chrono::hours(1));
    });
    timer.timeout([&] { callbacks.push_back(1); }, std::chrono::milliseconds(1));

    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    io_context.poll();

    EXPECT_EQ(callbacks, std::vector<int>{1});
}

TEST_F(LibTimerUnitTest, callback_may_destroy_its_timer) {
    boost::asio::io_context io_context;

    auto at_timer = std::make_unique<Everest::SteadyTimer>(&io_context);
    at_timer->at([&at_timer]() -> void { at_timer.reset(); }, date::utc_clock::now());
    auto timeout_timer = std::make_unique<Everest::SteadyTimer>(&io_context);
    timeout_timer->timeout([&timeout_timer]() -> void { timeout_timer.reset(); }, std::chrono::milliseconds(1));

    io_context.run_for(std::chrono::milliseconds(200));

    EXPECT_EQ(at_timer, nullptr);
    EXPECT_EQ(timeout_timer, nullptr);
}

TEST_F(LibTimerUnitTest, timer_armed_by_its_callback_is_running) {
    boost::asio::io_context io_context;
    Everest::SteadyTimer timer(&io_context);
    bool running_in_callback = true;

    timer.timeout(
        [&timer, &running_in_callback]() -> void {
            running_in_callback = timer.is_running();
            timer.timeout([]() -> void {}, std::chrono::hours(1));
        },
        std::chrono::milliseconds(1));
    io_context.run_for(std::chrono::milliseconds(200));

    EXPECT_FALSE(running_in_callback);
    EXPECT_TRUE(timer.is_running());
}

TEST_F(LibTimerUnitTest, waiting_timer_can_be_destroyed) {
    boost::asio::io_context io_context;

    auto at_timer = std::make_unique<Everest::SteadyTimer>(&io_context);
    at_timer->at([]() -> void {}, date::utc_clock::now() + std::chrono::hours(1));
    at_timer.reset();
    auto timeout_timer = std::make_unique<Everest::SteadyTimer>(&io_context);
    timeout_timer->timeout([]() -> void {}, std::chrono::hours(1));
    timeout_timer.reset();
    auto interval_timer = std::make_unique<Everest::SteadyTimer>(&io_context);
    interval_timer->interval([]() -> void {}, std::chrono::hours(1));
    interval_timer.reset();

    EXPECT_EQ(io_context.poll(), 3);
}

TEST_F(LibTimerUnitTest, waiting_timer_is_running_after_it_is_armed_again) {
    boost::asio::io_context io_context;
    Everest::SteadyTimer timeout_timer(&io_context);
    Everest::SteadyTimer interval_timer(&io_context);

    timeout_timer.timeout([]() -> void {}, std::chrono::hours(1));
    timeout_timer.timeout([]() -> void {}, std::chrono::hours(1));
    interval_timer.interval([]() -> void {}, std::chrono::hours(1));
    interval_timer.interval([]() -> void {}, std::chrono::hours(1));

    EXPECT_EQ(io_context.poll(), 2);
    EXPECT_TRUE(timeout_timer.is_running());
    EXPECT_TRUE(interval_timer.is_running());
}

TEST_F(LibTimerUnitTest, timer_can_be_destroyed_while_its_callback_arms_it) {
    std::promise<void> callback_started;
    auto timer = std::make_unique<Everest::SteadyTimer>();
    Everest::SteadyTimer& armed_timer = *timer;

    timer->timeout(
        [&armed_timer, &callback_started]() -> void {
            callback_started.set_value();
            // Sleep long enough for the destructor to cancel the timer before it is armed again.
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            armed_timer.timeout([]() -> void {}, std::chrono::hours(1));
        },
        std::chrono::milliseconds(1));
    ASSERT_EQ(callback_started.get_future().wait_for(std::chrono::seconds(5)), std::future_status::ready);

    timer.reset();
}
} // namespace libtimer
