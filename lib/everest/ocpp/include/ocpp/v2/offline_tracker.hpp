// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <atomic>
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
/// before \ref EARLIEST_PLAUSIBLE_TIME count as a clock that is not set; stored, they mark an offline period that
/// started at an unknown time. A stored time that is before it, or in the future, cannot be compared with the clock:
/// the offline period then lasts at least since startup, for an unknown time. If that is because the clock was not
/// set yet, or because the stored time could not be read, the duration is known again if the clock can be compared
/// with the stored time by the time the connection is restored. A stored time in the future of a set clock means
/// that one of the two is wrong, so it is replaced by a time that marks an unknown start.
///
/// The stored time of an offline period that continues after a restart stays until the connection is restored. A
/// clock that is set or corrected in the meantime can then show that the period was longer than it seemed at startup.
class OfflineTracker {
public:
    /// \brief Times before this are treated as a clock that is not set yet
    static constexpr auto EARLIEST_PLAUSIBLE_TIME = "2020-02-12T10:00:00Z";

    enum class OfflineDuration {
        Known,   ///< the connectivity manager holds the start of the offline period
        Unknown, ///< the offline period started before the time the connectivity manager holds, at an unknown time
    };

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
    /// \return OfflineDuration::Unknown if the stored period cannot be read or compared with the clock; the offline
    /// period then starts now in the connectivity manager, but may have started earlier
    [[nodiscard]] OfflineDuration restore();

    /// \brief End the stored offline period.
    /// \return for an offline period that continued after a restart: its duration from the stored start, if the clock
    /// can be compared with it by now. Not for a stored start that was in the future of a set clock at the restart.
    std::optional<std::chrono::steady_clock::duration> on_connected();

    /// \brief Store the start of the offline period that the connectivity manager recorded, unless the offline period
    /// from before the restart has not ended yet.
    void on_disconnected();

private:
    void store(const std::optional<DateTime>& offline_since);

    DatabaseHandlerInterface& m_database_handler;
    ConnectivityManagerInterface& m_connectivity_manager;
    SystemClock m_system_clock;
    SteadyClock m_steady_clock;
    std::atomic<bool> m_keep_stored_start{false};
    std::atomic<bool> m_compare_at_reconnect{false};
};

} // namespace v2
} // namespace ocpp
