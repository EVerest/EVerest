// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gtest/gtest.h>

#include "connector_lock_confirmation.hpp"

#include <thread>

namespace {
using module::ConnectorLockConfirmation;
using Event = ConnectorLockConfirmation::Event;
using LockState = ConnectorLockConfirmation::LockState;
using namespace std::chrono_literals;

struct ConnectorLockConfirmationTest : public ::testing::Test {
    ConnectorLockConfirmation lock;
    const ConnectorLockConfirmation::Clock::time_point t0{};

    void SetUp() override {
        lock.set_timeout(5000ms);
    }
};

TEST_F(ConnectorLockConfirmationTest, DisabledCountsAsConfirmedAndNeverTimesOut) {
    lock.set_timeout(0ms);
    lock.lock_commanded(t0);

    EXPECT_TRUE(lock.confirmed());
    EXPECT_TRUE(lock.confirmed_or_start_wait(t0));
    EXPECT_EQ(lock.poll(t0 + 1h), Event::None);
}

TEST_F(ConnectorLockConfirmationTest, OnlyLockedIsConfirmed) {
    EXPECT_FALSE(lock.confirmed());
    lock.lock_state_reported(LockState::Locked);
    EXPECT_TRUE(lock.confirmed());
    lock.lock_state_reported(LockState::Unlocked);
    EXPECT_FALSE(lock.confirmed());
    lock.lock_state_reported(LockState::Unknown);
    EXPECT_FALSE(lock.confirmed());
}

TEST_F(ConnectorLockConfirmationTest, LockCommandTimesOutOnce) {
    lock.lock_commanded(t0);

    EXPECT_EQ(lock.poll(t0 + 4999ms), Event::None);
    EXPECT_EQ(lock.poll(t0 + 5000ms), Event::TimedOut);
    EXPECT_EQ(lock.poll(t0 + 1h), Event::None);
}

TEST_F(ConnectorLockConfirmationTest, NothingTimesOutWithoutLockCommandOrWait) {
    EXPECT_EQ(lock.poll(t0 + 1h), Event::None);
}

TEST_F(ConnectorLockConfirmationTest, LockedReportStopsTheTimeout) {
    lock.lock_commanded(t0);
    lock.lock_state_reported(LockState::Locked);

    EXPECT_EQ(lock.poll(t0 + 1h), Event::None);
}

TEST_F(ConnectorLockConfirmationTest, LockCommandWhileAlreadyLockedDoesNotTimeOut) {
    lock.lock_state_reported(LockState::Locked);
    lock.lock_commanded(t0);

    EXPECT_EQ(lock.poll(t0 + 1h), Event::None);
}

TEST_F(ConnectorLockConfirmationTest, UnlockCommandStopsTheTimeout) {
    lock.lock_commanded(t0);
    lock.unlock_commanded();

    EXPECT_EQ(lock.poll(t0 + 1h), Event::None);
}

TEST_F(ConnectorLockConfirmationTest, UnlockCommandDiscardsTheReportedLocked) {
    lock.lock_state_reported(LockState::Locked);
    lock.unlock_commanded();

    EXPECT_FALSE(lock.confirmed());

    lock.lock_commanded(t0);

    EXPECT_EQ(lock.poll(t0 + 5000ms), Event::TimedOut);
}

TEST_F(ConnectorLockConfirmationTest, LockedAfterUnlockCommandConfirmsAgain) {
    lock.lock_state_reported(LockState::Locked);
    lock.unlock_commanded();
    lock.lock_commanded(t0);

    lock.lock_state_reported(LockState::Locked);

    EXPECT_TRUE(lock.confirmed());
    EXPECT_EQ(lock.poll(t0 + 1h), Event::None);
}

TEST_F(ConnectorLockConfirmationTest, RepeatedLockCommandKeepsTheFirstStart) {
    lock.lock_commanded(t0);
    lock.lock_commanded(t0 + 3000ms);

    EXPECT_EQ(lock.poll(t0 + 5000ms), Event::TimedOut);
}

TEST_F(ConnectorLockConfirmationTest, WaitWithoutLockCommandStartsTheTimeout) {
    EXPECT_FALSE(lock.confirmed_or_start_wait(t0));

    EXPECT_EQ(lock.poll(t0 + 4999ms), Event::None);
    EXPECT_EQ(lock.poll(t0 + 5000ms), Event::TimedOut);
}

TEST_F(ConnectorLockConfirmationTest, WaitKeepsAPendingLockCommand) {
    lock.lock_commanded(t0);

    EXPECT_FALSE(lock.confirmed_or_start_wait(t0 + 3000ms));

    EXPECT_EQ(lock.poll(t0 + 5000ms), Event::TimedOut);
}

TEST_F(ConnectorLockConfirmationTest, LockedAfterTimeoutIsReportedOnce) {
    lock.lock_commanded(t0);
    ASSERT_EQ(lock.poll(t0 + 5000ms), Event::TimedOut);

    lock.lock_state_reported(LockState::Locked);

    EXPECT_EQ(lock.poll(t0 + 6000ms), Event::ConfirmedAfterTimeout);
    EXPECT_EQ(lock.poll(t0 + 7000ms), Event::None);
}

TEST_F(ConnectorLockConfirmationTest, LockedWithoutTimeoutReportsNothing) {
    lock.lock_commanded(t0);
    lock.lock_state_reported(LockState::Locked);

    EXPECT_EQ(lock.poll(t0 + 1000ms), Event::None);
}

TEST_F(ConnectorLockConfirmationTest, NewLockCommandAfterTimeoutTimesOutAgain) {
    lock.lock_commanded(t0);
    ASSERT_EQ(lock.poll(t0 + 5000ms), Event::TimedOut);
    lock.unlock_commanded();

    lock.lock_commanded(t0 + 10s);

    EXPECT_EQ(lock.poll(t0 + 15s), Event::TimedOut);
}

TEST_F(ConnectorLockConfirmationTest, UnlockWaitReturnsOnceUnlockedIsReported) {
    lock.lock_state_reported(LockState::Locked);
    const auto before = lock.unlock_command_count();
    lock.unlock_commanded();

    std::thread reporter([this] {
        std::this_thread::sleep_for(20ms);
        lock.lock_state_reported(LockState::Unlocked);
    });

    EXPECT_TRUE(lock.wait_for_unlock_confirmation(before, 10s));
    reporter.join();
}

TEST_F(ConnectorLockConfirmationTest, UnlockWaitSeesUnlockedReportedBeforeTheWait) {
    const auto before = lock.unlock_command_count();
    lock.unlock_commanded();
    lock.lock_state_reported(LockState::Unlocked);

    EXPECT_TRUE(lock.wait_for_unlock_confirmation(before, 0ms));
}

TEST_F(ConnectorLockConfirmationTest, UnlockWaitTimesOutWhileLocked) {
    const auto before = lock.unlock_command_count();
    lock.unlock_commanded();
    lock.lock_state_reported(LockState::Locked);

    EXPECT_FALSE(lock.wait_for_unlock_confirmation(before, 20ms));
}

TEST_F(ConnectorLockConfirmationTest, UnlockedReportedBeforeTheUnlockCommandDoesNotConfirmIt) {
    lock.lock_state_reported(LockState::Unlocked);
    const auto before = lock.unlock_command_count();
    lock.unlock_commanded();

    EXPECT_FALSE(lock.wait_for_unlock_confirmation(before, 20ms));
}

TEST_F(ConnectorLockConfirmationTest, UnlockedDoesNotConfirmAnUnlockThatIsNotCommandedYet) {
    lock.unlock_commanded();
    lock.lock_state_reported(LockState::Unlocked);
    lock.lock_commanded(t0);
    const auto before = lock.unlock_command_count();

    EXPECT_FALSE(lock.wait_for_unlock_confirmation(before, 20ms));
}

TEST_F(ConnectorLockConfirmationTest, UnlockWaitCoversAnUnlockCommandedDuringTheWait) {
    lock.lock_state_reported(LockState::Locked);
    const auto before = lock.unlock_command_count();

    std::thread reporter([this] {
        std::this_thread::sleep_for(20ms);
        lock.unlock_commanded();
        lock.lock_state_reported(LockState::Unlocked);
    });

    EXPECT_TRUE(lock.wait_for_unlock_confirmation(before, 10s));
    reporter.join();
}

TEST_F(ConnectorLockConfirmationTest, UnlockFailureEndsTheWait) {
    const auto before = lock.unlock_command_count();
    lock.unlock_commanded();

    std::thread reporter([this] {
        std::this_thread::sleep_for(20ms);
        lock.unlock_failure_reported();
    });

    const auto start = std::chrono::steady_clock::now();
    EXPECT_FALSE(lock.wait_for_unlock_confirmation(before, 10s));
    EXPECT_LT(std::chrono::steady_clock::now() - start, 5s);
    reporter.join();
}

TEST_F(ConnectorLockConfirmationTest, UnlockFailureBeforeTheUnlockCommandDoesNotEndTheWait) {
    lock.unlock_failure_reported();
    const auto before = lock.unlock_command_count();
    lock.unlock_commanded();

    std::thread reporter([this] {
        std::this_thread::sleep_for(20ms);
        lock.lock_state_reported(LockState::Unlocked);
    });

    EXPECT_TRUE(lock.wait_for_unlock_confirmation(before, 10s));
    reporter.join();
}

TEST_F(ConnectorLockConfirmationTest, UnlockWaitIgnoresTheLockTimeoutSetting) {
    lock.set_timeout(0ms);
    const auto before = lock.unlock_command_count();
    lock.unlock_commanded();

    EXPECT_FALSE(lock.wait_for_unlock_confirmation(before, 20ms));
}

} // namespace
