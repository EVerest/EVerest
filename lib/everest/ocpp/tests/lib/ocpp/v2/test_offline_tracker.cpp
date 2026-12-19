// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <chrono>
#include <optional>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "connectivity_manager_mock.hpp"
#include "database_testing_utils.hpp"
#include "mocks/database_handler_mock.hpp"

#include <everest/database/exceptions.hpp>
#include <ocpp/v2/database_handler.hpp>
#include <ocpp/v2/offline_tracker.hpp>

using namespace ocpp;
using namespace ocpp::v2;
using namespace std::chrono_literals;
using OfflineDuration = OfflineTracker::OfflineDuration;

namespace {

class OfflineTrackerTest : public DatabaseTestingUtils {
protected:
    DatabaseHandler database_handler{std::make_unique<everest::db::sqlite::Connection>("file::memory:?cache=shared"),
                                     std::filesystem::path(MIGRATION_FILES_LOCATION_V2)};
    testing::NiceMock<ConnectivityManagerMock> connectivity_manager;
    DateTime system_now{"2026-12-14T10:00:00Z"};
    std::chrono::steady_clock::time_point steady_now{std::chrono::hours(5)};
    OfflineTracker tracker{database_handler, connectivity_manager, [this] { return this->system_now; },
                           [this] { return this->steady_now; }};

    OfflineTrackerTest() {
        this->database_handler.open_connection();
    }
};

TEST_F(OfflineTrackerTest, RestoreWithoutStoredPeriodStartsOfflinePeriodNow) {
    EXPECT_CALL(connectivity_manager, restore_time_disconnected(steady_now));

    EXPECT_EQ(tracker.restore(), OfflineDuration::Known);

    // Kept for a restart before the first connection
    EXPECT_EQ(database_handler.get_offline_since(), std::optional<DateTime>{system_now});
}

TEST_F(OfflineTrackerTest, RestoreContinuesStoredPeriod) {
    const DateTime before_restart{"2026-12-14T09:45:00Z"};
    database_handler.set_offline_since(before_restart);
    EXPECT_CALL(connectivity_manager, restore_time_disconnected(steady_now - 15min));

    EXPECT_EQ(tracker.restore(), OfflineDuration::Known);

    EXPECT_EQ(database_handler.get_offline_since(), std::optional<DateTime>{before_restart});
}

TEST_F(OfflineTrackerTest, RestoreContinuesStoredPeriodLongerThanUptime) {
    steady_now = std::chrono::steady_clock::time_point{10s};
    database_handler.set_offline_since(DateTime{"2026-12-13T10:00:00Z"});
    EXPECT_CALL(connectivity_manager, restore_time_disconnected(std::chrono::steady_clock::time_point{10s - 24h}));

    EXPECT_EQ(tracker.restore(), OfflineDuration::Known);
}

TEST_F(OfflineTrackerTest, RestoreContinuesStoredPeriodAtEarliestPlausibleTime) {
    const DateTime earliest{OfflineTracker::EARLIEST_PLAUSIBLE_TIME};
    database_handler.set_offline_since(earliest);
    const auto offline_duration = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
        system_now.to_time_point() - earliest.to_time_point());
    EXPECT_CALL(connectivity_manager, restore_time_disconnected(steady_now - offline_duration));

    EXPECT_EQ(tracker.restore(), OfflineDuration::Known);

    EXPECT_EQ(database_handler.get_offline_since(), std::optional<DateTime>{earliest});
}

TEST_F(OfflineTrackerTest, RestoreReportsUnknownDurationIfStoredPeriodIsInTheFuture) {
    database_handler.set_offline_since(DateTime{"2026-12-14T11:00:00Z"});
    EXPECT_CALL(connectivity_manager, restore_time_disconnected(steady_now)).Times(2);

    EXPECT_EQ(tracker.restore(), OfflineDuration::Unknown);

    const auto stored = database_handler.get_offline_since();
    ASSERT_TRUE(stored.has_value());
    EXPECT_LT(stored.value(), DateTime{OfflineTracker::EARLIEST_PLAUSIBLE_TIME});
    // Also unknown after the clock has passed the time that was stored
    system_now = DateTime{"2026-12-14T12:00:00Z"};
    EXPECT_EQ(tracker.restore(), OfflineDuration::Unknown);
}

TEST_F(OfflineTrackerTest, RestoreReportsUnknownDurationIfStoredPeriodIsBeforeEarliestPlausibleTime) {
    const DateTime stored{"1970-01-01T00:00:10Z"};
    database_handler.set_offline_since(stored);
    EXPECT_CALL(connectivity_manager, restore_time_disconnected(steady_now));

    EXPECT_EQ(tracker.restore(), OfflineDuration::Unknown);

    EXPECT_EQ(database_handler.get_offline_since(), std::optional<DateTime>{stored});
}

TEST_F(OfflineTrackerTest, RestoreWithClockNotSetStoresStartAtUnknownTime) {
    system_now = DateTime{"1970-01-01T00:00:10Z"};
    EXPECT_CALL(connectivity_manager, restore_time_disconnected(steady_now)).Times(2);

    EXPECT_EQ(tracker.restore(), OfflineDuration::Known);

    EXPECT_EQ(database_handler.get_offline_since(), std::optional<DateTime>{system_now});
    // Another restart before the connection is restored cannot know when the offline period started
    system_now = DateTime{"2026-12-14T10:00:00Z"};
    EXPECT_EQ(tracker.restore(), OfflineDuration::Unknown);
}

TEST_F(OfflineTrackerTest, RestoreWithClockNotSetReportsUnknownDurationAndKeepsStoredPeriod) {
    const DateTime before_restart{"2026-12-14T09:45:00Z"};
    database_handler.set_offline_since(before_restart);
    system_now = DateTime{"1970-01-01T00:00:10Z"};
    EXPECT_CALL(connectivity_manager, restore_time_disconnected(steady_now)).Times(2);

    EXPECT_EQ(tracker.restore(), OfflineDuration::Unknown);

    // Another restart with the clock still not set is handled the same way
    EXPECT_EQ(database_handler.get_offline_since(), std::optional<DateTime>{before_restart});
    EXPECT_EQ(tracker.restore(), OfflineDuration::Unknown);
}

// ChargePoint::start() can run again while connected
TEST_F(OfflineTrackerTest, RestoreWhileConnectedHasNoEffect) {
    ON_CALL(connectivity_manager, is_websocket_connected()).WillByDefault(testing::Return(true));
    EXPECT_CALL(connectivity_manager, restore_time_disconnected(testing::_)).Times(0);

    EXPECT_EQ(tracker.restore(), OfflineDuration::Known);

    EXPECT_FALSE(database_handler.get_offline_since().has_value());
}

TEST_F(OfflineTrackerTest, ConnectedClearsStoredPeriod) {
    database_handler.set_offline_since(DateTime{"2026-12-14T09:45:00Z"});

    EXPECT_FALSE(tracker.on_connected().has_value());

    EXPECT_FALSE(database_handler.get_offline_since().has_value());
}

// The clock can be corrected after the restart, for example from the CSMS
TEST_F(OfflineTrackerTest, ConnectedAfterKnownDurationReportsDurationFromStoredStart) {
    database_handler.set_offline_since(DateTime{"2026-12-14T09:45:00Z"});
    ASSERT_EQ(tracker.restore(), OfflineDuration::Known);
    system_now = DateTime{"2026-12-14T14:00:00Z"};

    EXPECT_EQ(tracker.on_connected(), std::optional<std::chrono::steady_clock::duration>{4h + 15min});

    EXPECT_FALSE(database_handler.get_offline_since().has_value());
}

TEST_F(OfflineTrackerTest, ConnectedAfterRestoreWithoutStoredPeriodReportsNothing) {
    ASSERT_EQ(tracker.restore(), OfflineDuration::Known);
    system_now = DateTime{"2026-12-14T10:05:00Z"};

    EXPECT_FALSE(tracker.on_connected().has_value());

    EXPECT_FALSE(database_handler.get_offline_since().has_value());
}

TEST_F(OfflineTrackerTest, ConnectedReportsDurationOnceClockIsSet) {
    database_handler.set_offline_since(DateTime{"2026-12-14T09:45:00Z"});
    const auto clock_set = system_now;
    system_now = DateTime{"1970-01-01T00:00:10Z"};
    ASSERT_EQ(tracker.restore(), OfflineDuration::Unknown);
    system_now = clock_set;

    EXPECT_EQ(tracker.on_connected(), std::optional<std::chrono::steady_clock::duration>{15min});

    EXPECT_FALSE(database_handler.get_offline_since().has_value());
    // Only an offline period that continued after the restart reports a duration
    database_handler.set_offline_since(DateTime{"2026-12-14T09:55:00Z"});
    EXPECT_FALSE(tracker.on_connected().has_value());
}

TEST_F(OfflineTrackerTest, ConnectedWithClockStillNotSetReportsNothing) {
    database_handler.set_offline_since(DateTime{"2026-12-14T09:45:00Z"});
    system_now = DateTime{"1970-01-01T00:00:10Z"};
    ASSERT_EQ(tracker.restore(), OfflineDuration::Unknown);
    system_now = DateTime{"1970-01-01T00:01:10Z"};

    EXPECT_FALSE(tracker.on_connected().has_value());

    EXPECT_FALSE(database_handler.get_offline_since().has_value());
}

// A stored time in the future of a set clock means that one of the two is wrong
TEST_F(OfflineTrackerTest, ConnectedAfterStoredPeriodInTheFutureReportsNothing) {
    database_handler.set_offline_since(DateTime{"2026-12-14T11:00:00Z"});
    ASSERT_EQ(tracker.restore(), OfflineDuration::Unknown);
    system_now = DateTime{"2026-12-14T11:05:00Z"};

    EXPECT_FALSE(tracker.on_connected().has_value());

    EXPECT_FALSE(database_handler.get_offline_since().has_value());
}

TEST_F(OfflineTrackerTest, DisconnectedStoresStartOfOfflinePeriod) {
    ON_CALL(connectivity_manager, get_time_disconnected()).WillByDefault(testing::Return(steady_now - 30s));

    tracker.on_disconnected();

    EXPECT_EQ(database_handler.get_offline_since(), std::optional<DateTime>{DateTime{"2026-12-14T09:59:30Z"}});
}

TEST_F(OfflineTrackerTest, DisconnectedWithClockNotSetStoresStartAtUnknownTime) {
    system_now = DateTime{"1970-01-01T00:00:10Z"};
    ON_CALL(connectivity_manager, get_time_disconnected()).WillByDefault(testing::Return(steady_now));

    tracker.on_disconnected();

    EXPECT_EQ(database_handler.get_offline_since(), std::optional<DateTime>{system_now});
    system_now = DateTime{"2026-12-14T10:00:00Z"};
    EXPECT_EQ(tracker.restore(), OfflineDuration::Unknown);
}

// Failed connection attempts end in a disconnect too
TEST_F(OfflineTrackerTest, DisconnectedBeforeFirstConnectionKeepsStoredStart) {
    const DateTime before_restart{"2026-12-14T09:45:00Z"};
    database_handler.set_offline_since(before_restart);
    ASSERT_EQ(tracker.restore(), OfflineDuration::Known);
    ON_CALL(connectivity_manager, get_time_disconnected()).WillByDefault(testing::Return(steady_now));
    steady_now += 1min;
    system_now = DateTime{"2026-12-14T10:01:00Z"};

    tracker.on_disconnected();

    EXPECT_EQ(database_handler.get_offline_since(), std::optional<DateTime>{before_restart});
    // A disconnect after the connection was restored starts a new offline period
    ASSERT_EQ(tracker.on_connected(), std::optional<std::chrono::steady_clock::duration>{16min});
    ON_CALL(connectivity_manager, get_time_disconnected()).WillByDefault(testing::Return(steady_now));
    tracker.on_disconnected();
    EXPECT_EQ(database_handler.get_offline_since(), std::optional<DateTime>{system_now});
}

TEST_F(OfflineTrackerTest, DisconnectedBeforeFirstConnectionKeepsStoredStartOfUnknownDuration) {
    const DateTime stored{"2020-01-01T00:00:00Z"};
    database_handler.set_offline_since(stored);
    ASSERT_EQ(tracker.restore(), OfflineDuration::Unknown);
    ON_CALL(connectivity_manager, get_time_disconnected()).WillByDefault(testing::Return(steady_now));

    tracker.on_disconnected();

    EXPECT_EQ(database_handler.get_offline_since(), std::optional<DateTime>{stored});
}

TEST_F(OfflineTrackerTest, DisconnectedBeforeFirstConnectionStoresStartupTimeOnceClockIsSet) {
    system_now = DateTime{"1970-01-01T00:00:10Z"};
    ASSERT_EQ(tracker.restore(), OfflineDuration::Known);
    ON_CALL(connectivity_manager, get_time_disconnected()).WillByDefault(testing::Return(steady_now));
    steady_now += 1min;
    system_now = DateTime{"2026-12-14T10:01:00Z"};

    tracker.on_disconnected();

    EXPECT_EQ(database_handler.get_offline_since(), std::optional<DateTime>{DateTime{"2026-12-14T10:00:00Z"}});
}

class OfflineTrackerDatabaseErrorTest : public ::testing::Test {
protected:
    testing::NiceMock<ocpp::v2::DatabaseHandlerMock> database_handler;
    testing::NiceMock<ConnectivityManagerMock> connectivity_manager;
    const std::chrono::steady_clock::time_point steady_now{5h};
    OfflineTracker tracker{database_handler, connectivity_manager, [] { return DateTime{"2026-12-14T10:00:00Z"}; },
                           [this] { return this->steady_now; }};
};

TEST_F(OfflineTrackerDatabaseErrorTest, ReadErrorReportsUnknownDuration) {
    ON_CALL(database_handler, get_offline_since())
        .WillByDefault(testing::Throw(everest::db::QueryExecutionException("read failed")));
    EXPECT_CALL(connectivity_manager, restore_time_disconnected(steady_now));

    EXPECT_EQ(tracker.restore(), OfflineDuration::Unknown);
    std::optional<std::chrono::steady_clock::duration> offline_duration;
    EXPECT_NO_THROW(offline_duration = tracker.on_connected());
    EXPECT_FALSE(offline_duration.has_value());
}

TEST_F(OfflineTrackerDatabaseErrorTest, ReadErrorAtRestoreThenReadAtReconnectReportsDuration) {
    EXPECT_CALL(database_handler, get_offline_since())
        .WillOnce(testing::Throw(everest::db::QueryExecutionException("read failed")))
        .WillOnce(testing::Return(DateTime{"2026-12-14T09:45:00Z"}));
    ASSERT_EQ(tracker.restore(), OfflineDuration::Unknown);

    EXPECT_EQ(tracker.on_connected(), std::optional<std::chrono::steady_clock::duration>{15min});
}

TEST_F(OfflineTrackerDatabaseErrorTest, WriteErrorsAreNotThrown) {
    ON_CALL(database_handler, get_offline_since()).WillByDefault(testing::Return(std::nullopt));
    ON_CALL(database_handler, set_offline_since(testing::_))
        .WillByDefault(testing::Throw(everest::db::QueryExecutionException("write failed")));
    ON_CALL(connectivity_manager, get_time_disconnected()).WillByDefault(testing::Return(steady_now));
    EXPECT_CALL(connectivity_manager, restore_time_disconnected(steady_now));

    EXPECT_EQ(tracker.restore(), OfflineDuration::Known);
    EXPECT_NO_THROW(tracker.on_connected());
    EXPECT_NO_THROW(tracker.on_disconnected());
}

} // namespace
