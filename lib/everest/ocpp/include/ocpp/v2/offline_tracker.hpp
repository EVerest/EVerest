// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <chrono>
#include <functional>
#include <optional>

#include <ocpp/common/types.hpp>

namespace ocpp {

class ConnectivityManagerInterface;

namespace v2 {

class DatabaseHandlerInterface;

/// \brief Keeps the start of the offline period in the database, so that charging profiles with maxOfflineDuration
/// also expire when the charging station restarts while offline (OCPP 2.1 K01.FR.101).
///
/// While the process runs, the connectivity manager tracks the offline period on the steady clock. The database holds
/// its start as wall-clock time, the only time that can be compared after a restart. At startup the station is not
/// connected yet, so an offline period starts then unless one was stored before the restart.
///
/// A station without a real-time clock can start with a clock years in the past and set it later. Wall-clock times
/// before \ref EARLIEST_PLAUSIBLE_TIME are therefore not stored, and a stored time that is before it or in the future
/// counts as an offline period that starts at startup.
class OfflineTracker {
public:
    /// \brief Times before this are treated as a clock that is not set yet
    static constexpr auto EARLIEST_PLAUSIBLE_TIME = "2020-02-12T10:00:00Z";

    using SystemClock = std::function<DateTime()>;
    using SteadyClock = std::function<std::chrono::steady_clock::time_point()>;

    /// \param system_clock returns the current wall-clock time, replaceable for tests
    /// \param steady_clock returns the current steady clock time, replaceable for tests
    OfflineTracker(
        DatabaseHandlerInterface& database_handler, ConnectivityManagerInterface& connectivity_manager,
        SystemClock system_clock = [] { return DateTime(); },
        SteadyClock steady_clock = [] { return std::chrono::steady_clock::now(); });

    /// \brief Continue the offline period stored before the restart, or start one now. Call it before connecting; it
    /// has no effect while connected.
    void restore();

    /// \brief End the stored offline period.
    void on_connected();

    /// \brief Store the start of the offline period that the connectivity manager recorded.
    void on_disconnected();

private:
    void store(const std::optional<DateTime>& offline_since);

    DatabaseHandlerInterface& m_database_handler;
    ConnectivityManagerInterface& m_connectivity_manager;
    SystemClock m_system_clock;
    SteadyClock m_steady_clock;
};

} // namespace v2
} // namespace ocpp
