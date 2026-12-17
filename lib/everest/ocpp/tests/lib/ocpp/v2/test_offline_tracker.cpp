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

    tracker.restore();

    // Kept for a restart before the first connection
    EXPECT_EQ(database_handler.get_offline_since(), std::optional<DateTime>{system_now});
}

TEST_F(OfflineTrackerTest, RestoreContinuesStoredPeriod) {
    const DateTime before_restart{"2026-12-14T09:45:00Z"};
    database_handler.set_offline_since(before_restart);
    EXPECT_CALL(connectivity_manager, restore_time_disconnected(steady_now - 15min));

    tracker.restore();

    EXPECT_EQ(database_handler.get_offline_since(), std::optional<DateTime>{before_restart});
}

TEST_F(OfflineTrackerTest, RestoreContinuesStoredPeriodLongerThanUptime) {
    steady_now = std::chrono::steady_clock::time_point{10s};
    database_handler.set_offline_since(DateTime{"2026-12-13T10:00:00Z"});
    EXPECT_CALL(connectivity_manager, restore_time_disconnected(std::chrono::steady_clock::time_point{10s - 24h}));

    tracker.restore();
}

TEST_F(OfflineTrackerTest, RestoreContinuesStoredPeriodAtEarliestPlausibleTime) {
    const DateTime earliest{OfflineTracker::EARLIEST_PLAUSIBLE_TIME};
    database_handler.set_offline_since(earliest);
    const auto offline_duration = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
        system_now.to_time_point() - earliest.to_time_point());
    EXPECT_CALL(connectivity_manager, restore_time_disconnected(steady_now - offline_duration));

    tracker.restore();

    EXPECT_EQ(database_handler.get_offline_since(), std::optional<DateTime>{earliest});
}

TEST_F(OfflineTrackerTest, RestoreStartsOfflinePeriodNowIfStoredPeriodIsInTheFuture) {
    database_handler.set_offline_since(DateTime{"2026-12-14T11:00:00Z"});
    EXPECT_CALL(connectivity_manager, restore_time_disconnected(steady_now));

    tracker.restore();

    EXPECT_EQ(database_handler.get_offline_since(), std::optional<DateTime>{system_now});
}

TEST_F(OfflineTrackerTest, RestoreStartsOfflinePeriodNowIfStoredPeriodIsBeforeClockWasSet) {
    database_handler.set_offline_since(DateTime{"1970-01-01T00:00:10Z"});
    EXPECT_CALL(connectivity_manager, restore_time_disconnected(steady_now));

    tracker.restore();

    EXPECT_EQ(database_handler.get_offline_since(), std::optional<DateTime>{system_now});
}

TEST_F(OfflineTrackerTest, RestoreWithClockNotSetStoresNothing) {
    system_now = DateTime{"1970-01-01T00:00:10Z"};
    EXPECT_CALL(connectivity_manager, restore_time_disconnected(steady_now));

    tracker.restore();

    EXPECT_FALSE(database_handler.get_offline_since().has_value());
}

TEST_F(OfflineTrackerTest, RestoreWithClockNotSetKeepsStoredPeriod) {
    const DateTime before_restart{"2026-12-14T09:45:00Z"};
    database_handler.set_offline_since(before_restart);
    system_now = DateTime{"1970-01-01T00:00:10Z"};
    EXPECT_CALL(connectivity_manager, restore_time_disconnected(steady_now));

    tracker.restore();

    EXPECT_EQ(database_handler.get_offline_since(), std::optional<DateTime>{before_restart});
}

// ChargePoint::start() can run again while connected
TEST_F(OfflineTrackerTest, RestoreWhileConnectedHasNoEffect) {
    ON_CALL(connectivity_manager, is_websocket_connected()).WillByDefault(testing::Return(true));
    EXPECT_CALL(connectivity_manager, restore_time_disconnected(testing::_)).Times(0);

    tracker.restore();

    EXPECT_FALSE(database_handler.get_offline_since().has_value());
}

TEST_F(OfflineTrackerTest, ConnectedClearsStoredPeriod) {
    database_handler.set_offline_since(DateTime{"2026-12-14T09:45:00Z"});

    tracker.on_connected();

    EXPECT_FALSE(database_handler.get_offline_since().has_value());
}

TEST_F(OfflineTrackerTest, DisconnectedStoresStartOfOfflinePeriod) {
    ON_CALL(connectivity_manager, get_time_disconnected()).WillByDefault(testing::Return(steady_now - 30s));

    tracker.on_disconnected();

    EXPECT_EQ(database_handler.get_offline_since(), std::optional<DateTime>{DateTime{"2026-12-14T09:59:30Z"}});
}

TEST_F(OfflineTrackerTest, DisconnectedWithClockNotSetStoresNothing) {
    system_now = DateTime{"1970-01-01T00:00:10Z"};
    ON_CALL(connectivity_manager, get_time_disconnected()).WillByDefault(testing::Return(steady_now));

    tracker.on_disconnected();

    EXPECT_FALSE(database_handler.get_offline_since().has_value());
}

TEST(OfflineTrackerDatabaseErrorTest, DatabaseErrorsDoNotStopTracking) {
    testing::NiceMock<ocpp::v2::DatabaseHandlerMock> database_handler;
    testing::NiceMock<ConnectivityManagerMock> connectivity_manager;
    const std::chrono::steady_clock::time_point steady_now{5h};
    OfflineTracker tracker{database_handler, connectivity_manager, [] { return DateTime{"2026-12-14T10:00:00Z"}; },
                           [steady_now] { return steady_now; }};
    ON_CALL(database_handler, get_offline_since())
        .WillByDefault(testing::Throw(everest::db::QueryExecutionException("read failed")));
    ON_CALL(database_handler, set_offline_since(testing::_))
        .WillByDefault(testing::Throw(everest::db::QueryExecutionException("write failed")));
    ON_CALL(connectivity_manager, get_time_disconnected()).WillByDefault(testing::Return(steady_now));

    EXPECT_CALL(connectivity_manager, restore_time_disconnected(steady_now));
    EXPECT_NO_THROW(tracker.restore());
    EXPECT_NO_THROW(tracker.on_connected());
    EXPECT_NO_THROW(tracker.on_disconnected());
}

} // namespace
