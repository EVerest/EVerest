// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gtest/gtest.h>

#include <chrono>

#include <ocpp/common/websocket/connection_failure_log.hpp>

using namespace std::chrono_literals;

namespace ocpp {
namespace {

constexpr auto REMINDER_INTERVAL = 10min;
const auto START = ConnectionFailureLog::clock::time_point{} + 1h;

TEST(ConnectionFailureLog, FirstFailureIsReported) {
    ConnectionFailureLog log{REMINDER_INTERVAL};
    EXPECT_FALSE(log.is_failing());

    const auto decision = log.on_failure("connection refused", START);

    EXPECT_TRUE(decision.report);
    EXPECT_EQ(decision.unreported_repeats, 0);
    EXPECT_TRUE(log.is_failing());
}

TEST(ConnectionFailureLog, RepeatedFailureIsNotReportedWithinTheReminderInterval) {
    ConnectionFailureLog log{REMINDER_INTERVAL};
    log.on_failure("connection refused", START);

    const auto first_repeat = log.on_failure("connection refused", START + 1s);
    const auto second_repeat = log.on_failure("connection refused", START + REMINDER_INTERVAL - 1s);

    EXPECT_FALSE(first_repeat.report);
    EXPECT_EQ(first_repeat.unreported_repeats, 1);
    EXPECT_FALSE(second_repeat.report);
    EXPECT_EQ(second_repeat.unreported_repeats, 2);
}

TEST(ConnectionFailureLog, RepeatedFailureIsReportedAgainAfterTheReminderInterval) {
    ConnectionFailureLog log{REMINDER_INTERVAL};
    log.on_failure("connection refused", START);
    log.on_failure("connection refused", START + 1s);
    log.on_failure("connection refused", START + 2s);

    const auto reminder = log.on_failure("connection refused", START + REMINDER_INTERVAL);
    const auto after_reminder = log.on_failure("connection refused", START + REMINDER_INTERVAL + 1s);

    EXPECT_TRUE(reminder.report);
    EXPECT_EQ(reminder.unreported_repeats, 2);
    EXPECT_FALSE(after_reminder.report);
    EXPECT_EQ(after_reminder.unreported_repeats, 1);
}

TEST(ConnectionFailureLog, DifferentFailureIsReportedAtOnce) {
    ConnectionFailureLog log{REMINDER_INTERVAL};
    log.on_failure("connection refused", START);
    log.on_failure("connection refused", START + 1s);

    const auto decision = log.on_failure("unable to create ssl context", START + 2s);

    EXPECT_TRUE(decision.report);
    EXPECT_EQ(decision.unreported_repeats, 0);
}

TEST(ConnectionFailureLog, SuccessCountsFailedAttemptsAndReportsTheNextFailureAgain) {
    ConnectionFailureLog log{REMINDER_INTERVAL};
    log.on_failure("connection refused", START);
    log.on_failure("connection refused", START + 1s);
    log.on_failure("unable to create ssl context", START + 2s);

    EXPECT_EQ(log.on_success(), 3);
    EXPECT_FALSE(log.is_failing());
    EXPECT_EQ(log.on_success(), 0);

    const auto decision = log.on_failure("unable to create ssl context", START + 3s);
    EXPECT_TRUE(decision.report);
    EXPECT_EQ(decision.unreported_repeats, 0);
}

} // namespace
} // namespace ocpp
