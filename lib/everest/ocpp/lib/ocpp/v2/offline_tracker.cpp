// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <ocpp/v2/offline_tracker.hpp>

#include <utility>

#include <everest/logging.hpp>
#include <ocpp/common/connectivity_manager.hpp>
#include <ocpp/v2/database_handler.hpp>

namespace ocpp::v2 {

namespace {
// Before OfflineTracker::EARLIEST_PLAUSIBLE_TIME, so it marks an offline period that started at an unknown time
constexpr auto UNKNOWN_START = "1970-01-01T00:00:00Z";

bool is_plausible(const DateTime& time) {
    static const DateTime earliest_plausible_time{OfflineTracker::EARLIEST_PLAUSIBLE_TIME};
    return earliest_plausible_time <= time;
}

std::optional<std::chrono::steady_clock::duration> offline_duration_since(const DateTime& offline_since,
                                                                          const DateTime& now) {
    if (not is_plausible(offline_since) or now < offline_since) {
        return std::nullopt;
    }
    return std::chrono::duration_cast<std::chrono::steady_clock::duration>(now.to_time_point() -
                                                                           offline_since.to_time_point());
}
} // namespace

OfflineTracker::OfflineTracker(DatabaseHandlerInterface& database_handler,
                               ConnectivityManagerInterface& connectivity_manager, SystemClock system_clock,
                               SteadyClock steady_clock) :
    m_database_handler{database_handler},
    m_connectivity_manager{connectivity_manager},
    m_system_clock{std::move(system_clock)},
    m_steady_clock{std::move(steady_clock)} {
}

OfflineTracker::OfflineDuration OfflineTracker::restore() {
    // ChargePoint::start() can run again while connected: there is no offline period to continue then
    if (this->m_connectivity_manager.is_websocket_connected()) {
        return OfflineDuration::Known;
    }
    const auto steady_now = this->m_steady_clock();
    std::optional<DateTime> stored;
    try {
        stored = this->m_database_handler.get_offline_since();
    } catch (const std::exception& e) {
        EVLOG_warning << "Could not read the stored offline time, the offline duration is unknown: " << e.what();
        this->m_connectivity_manager.restore_time_disconnected(steady_now);
        this->m_keep_stored_start = true;
        this->m_compare_at_reconnect = true;
        return OfflineDuration::Unknown;
    }

    const auto now = this->m_system_clock();
    if (not stored.has_value()) {
        // Also a time before EARLIEST_PLAUSIBLE_TIME, so that a restart before the clock is set knows that the
        // offline period started earlier
        this->store(now);
        this->m_connectivity_manager.restore_time_disconnected(steady_now);
        this->m_keep_stored_start = false;
        this->m_compare_at_reconnect = false;
        return OfflineDuration::Known;
    }

    // The stored time stays until the connection is restored, so that another restart is handled the same way
    this->m_keep_stored_start = true;
    if (const auto offline_duration = offline_duration_since(stored.value(), now); offline_duration.has_value()) {
        EVLOG_info << "Offline since " << stored.value() << ", before the restart";
        this->m_connectivity_manager.restore_time_disconnected(steady_now - offline_duration.value());
        // A clock that is plausible but behind can be corrected before the connection is restored
        this->m_compare_at_reconnect = true;
        return OfflineDuration::Known;
    }

    EVLOG_warning << "Stored offline time " << stored.value() << " cannot be compared with the clock at " << now
                  << ", the offline duration is unknown";
    this->m_connectivity_manager.restore_time_disconnected(steady_now);
    this->m_compare_at_reconnect = not is_plausible(now);
    if (is_plausible(now) and is_plausible(stored.value())) {
        // One of the two is wrong, so the start stays unknown also after the clock has passed it
        this->store(DateTime{UNKNOWN_START});
    }
    return OfflineDuration::Unknown;
}

std::optional<std::chrono::steady_clock::duration> OfflineTracker::on_connected() {
    std::optional<std::chrono::steady_clock::duration> offline_duration;
    this->m_keep_stored_start = false;
    if (this->m_compare_at_reconnect.exchange(false)) {
        try {
            const auto stored = this->m_database_handler.get_offline_since();
            const auto now = this->m_system_clock();
            if (stored.has_value()) {
                offline_duration = offline_duration_since(stored.value(), now);
                if (offline_duration.has_value()) {
                    EVLOG_info << "Offline since " << stored.value() << ", before the restart";
                }
            }
            if (not offline_duration.has_value()) {
                EVLOG_warning << "The offline period since before the restart cannot be compared with the clock at "
                              << now;
            }
        } catch (const std::exception& e) {
            EVLOG_warning << "Could not read the stored offline time, the offline duration is still unknown: "
                          << e.what();
        }
    }
    this->store(std::nullopt);
    return offline_duration;
}

void OfflineTracker::on_disconnected() {
    // Failed connection attempts also end in a disconnect, before the offline period from before the restart ended
    if (this->m_keep_stored_start) {
        return;
    }
    auto offline_since = this->m_system_clock();
    const auto time_disconnected = this->m_connectivity_manager.get_time_disconnected();
    if (time_disconnected.time_since_epoch() != std::chrono::steady_clock::duration::zero()) {
        const auto offline_duration =
            std::chrono::duration_cast<std::chrono::milliseconds>(this->m_steady_clock() - time_disconnected);
        offline_since = DateTime(offline_since.to_time_point() - offline_duration);
    }
    this->store(offline_since);
}

void OfflineTracker::store(const std::optional<DateTime>& offline_since) {
    try {
        this->m_database_handler.set_offline_since(offline_since);
    } catch (const std::exception& e) {
        EVLOG_warning << "Could not store the offline time: " << e.what();
    }
}

} // namespace ocpp::v2
