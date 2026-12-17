// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <ocpp/v2/offline_tracker.hpp>

#include <utility>

#include <everest/logging.hpp>
#include <ocpp/common/connectivity_manager.hpp>
#include <ocpp/v2/database_handler.hpp>

namespace ocpp::v2 {

namespace {
bool is_plausible(const DateTime& time) {
    static const DateTime earliest_plausible_time{OfflineTracker::EARLIEST_PLAUSIBLE_TIME};
    return earliest_plausible_time <= time;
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

void OfflineTracker::restore() {
    // ChargePoint::start() can run again while connected: there is no offline period to continue then
    if (this->m_connectivity_manager.is_websocket_connected()) {
        return;
    }
    std::optional<DateTime> stored;
    try {
        stored = this->m_database_handler.get_offline_since();
    } catch (const std::exception& e) {
        EVLOG_warning << "Could not read the stored offline time: " << e.what();
    }

    const auto now = this->m_system_clock();
    std::chrono::steady_clock::duration offline_duration{0};
    if (stored.has_value() and is_plausible(stored.value()) and stored.value() <= now) {
        offline_duration = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            now.to_time_point() - stored.value().to_time_point());
        EVLOG_info << "Offline since " << stored.value() << ", before the restart";
    } else {
        if (stored.has_value()) {
            EVLOG_info << "Stored offline time " << stored.value() << " is not plausible at " << now
                       << ", the offline period starts now";
        }
        if (is_plausible(now)) {
            this->store(now);
        }
    }
    this->m_connectivity_manager.restore_time_disconnected(this->m_steady_clock() - offline_duration);
}

void OfflineTracker::on_connected() {
    this->store(std::nullopt);
}

void OfflineTracker::on_disconnected() {
    auto offline_since = this->m_system_clock();
    const auto time_disconnected = this->m_connectivity_manager.get_time_disconnected();
    if (time_disconnected.time_since_epoch() != std::chrono::steady_clock::duration::zero()) {
        const auto offline_duration =
            std::chrono::duration_cast<std::chrono::milliseconds>(this->m_steady_clock() - time_disconnected);
        offline_since = DateTime(offline_since.to_time_point() - offline_duration);
    }
    if (is_plausible(offline_since)) {
        this->store(offline_since);
    }
}

void OfflineTracker::store(const std::optional<DateTime>& offline_since) {
    try {
        this->m_database_handler.set_offline_since(offline_since);
    } catch (const std::exception& e) {
        EVLOG_warning << "Could not store the offline time: " << e.what();
    }
}

} // namespace ocpp::v2
