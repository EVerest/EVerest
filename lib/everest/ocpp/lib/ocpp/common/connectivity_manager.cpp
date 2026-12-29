// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <ocpp/common/connectivity_manager.hpp>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <mutex>

#include <everest/logging.hpp>
#include <nlohmann/json.hpp>

namespace {
const auto WEBSOCKET_INIT_DELAY = std::chrono::seconds(2);
/// \brief Delay until the network configuration is read again when no slot of it can be dialed
const auto NO_USABLE_SLOT_DELAY = std::chrono::seconds(5);
const std::string VARIABLE_ATTRIBUTE_VALUE_SOURCE_INTERNAL = "internal";
/// \brief Default timeout for the return value (future) of the `configure_network_connection_profile_callback`
///        function.
constexpr std::int32_t default_network_config_timeout_seconds = 60;
} // namespace

namespace ocpp {

namespace {
bool is_same_csms(const std::optional<v2::NetworkConnectionProfile>& lhs, const v2::NetworkConnectionProfile& rhs) {
    return lhs.has_value() && lhs->ocppCsmsUrl == rhs.ocppCsmsUrl && lhs->securityProfile == rhs.securityProfile;
}
} // namespace

using NetworkConnectionProfile = ocpp::v2::NetworkConnectionProfile;
using OCPPInterfaceEnum = ocpp::v2::OCPPInterfaceEnum;
using SetNetworkProfileRequest = ocpp::v2::SetNetworkProfileRequest;

std::optional<NextSlotSelection> select_next_network_slot(const std::vector<std::int32_t>& priority_slots,
                                                          std::int32_t current_slot, int failed_slots_since_success,
                                                          std::optional<std::int32_t> last_successful_slot,
                                                          bool in_fallback) {
    if (priority_slots.empty()) {
        return std::nullopt;
    }

    // B10.FR.07: enter fallback once every priority entry has been tried since the last successful
    // connection, and stay pinned to the last-successful profile while in fallback. The pin is
    // sticky: a failed dial to the fallback target keeps re-dialing that same slot on the configured
    // RetryBackOff schedule (OCTT TC_B_49_CS rejects the first fallback attempt on purpose).
    if (last_successful_slot.has_value() &&
        (in_fallback || failed_slots_since_success >= static_cast<int>(priority_slots.size()))) {
        return NextSlotSelection{last_successful_slot.value(), true};
    }

    // Otherwise advance to the next entry in the priority list, wrapping around.
    const auto it = std::find(priority_slots.begin(), priority_slots.end(), current_slot);
    std::size_t next_index = 0;
    if (it != priority_slots.end()) {
        const auto current_index = static_cast<std::size_t>(it - priority_slots.begin());
        next_index = (current_index + 1) % priority_slots.size();
    }
    return NextSlotSelection{priority_slots[next_index], false};
}

ConnectivityManager::ConnectivityManager(ocpp::ConnectivityManagerConfiguration& configuration,
                                         std::shared_ptr<EvseSecurity> evse_security, const fs::path& share_path) :
    configuration{configuration},
    evse_security{std::move(evse_security)},
    share_path{share_path},
    websocket{nullptr},
    message_callback([](const std::string& /*message*/) {
        EVLOG_warning << "No message callback set in ConnectivityManager. Dropping message.";
    }),
    wants_to_be_connected{false},
    connected_ocpp_version{OcppProtocolVersion::Unknown} {
    this->cache_network_slots(this->read_network_slots());
    if (const auto slots = this->get_network_connection_slots(); !slots.empty()) {
        if (const auto profile = this->get_network_connection_profile(slots.front()); profile.has_value()) {
            this->configuration.set_active_message_timeout(profile->messageTimeout,
                                                           VARIABLE_ATTRIBUTE_VALUE_SOURCE_INTERNAL);
        }
    }
    // Seed the B10.FR.07 fallback target from the persisted active network profile so a fallback
    // can happen after a reboot, when the last successful connection was made in a prior process
    // lifetime. Reuses the already-persisted OCPPCommCtrlr.ActiveNetworkProfile device-model value.
    if (const auto persisted_slot = this->configuration.get_active_network_profile_slot(); persisted_slot.has_value()) {
        auto state = this->m_state.handle();
        state->last_successful_slot = persisted_slot;
    }
}

void ConnectivityManager::set_message_callback(const std::function<void(const std::string& message)>& callback) {
    this->message_callback = callback;
}

void ConnectivityManager::set_logging(std::shared_ptr<MessageLogging> logging) {
    this->logging = logging;
}

void ConnectivityManager::set_websocket_authorization_key(const std::string& authorization_key) {
    if (this->websocket != nullptr) {
        this->websocket->set_authorization_key(authorization_key);
        this->websocket->disconnect(WebsocketCloseReason::ServiceRestart);
    }
}

void ConnectivityManager::set_websocket_connection_options(const WebsocketConnectionOptions& connection_options) {
    if (this->websocket != nullptr) {
        this->websocket->set_connection_options(connection_options);
    }
}

void ConnectivityManager::set_websocket_connection_options_without_reconnect() {
    const auto dialed = this->get_dialed_profile();
    if (!dialed.has_value()) {
        return;
    }
    const auto slot = dialed->configurationSlot;
    const auto configured = this->configuration.read_network_connection_profile(slot);
    if (!is_same_csms(configured, dialed->connectionData)) {
        EVLOG_debug << "NetworkConfiguration slot " << slot << " changed, its options apply with the next dial";
        return;
    }
    const auto connection_options = this->get_ws_connection_options(slot);
    if (!connection_options.has_value() ||
        connection_options->security_profile != dialed->connectionData.securityProfile) {
        return;
    }
    this->set_websocket_connection_options(connection_options.value());
    auto state = this->m_state.handle();
    if (state->dialed_profile.has_value() && state->dialed_profile->configurationSlot == slot) {
        state->dialed_profile->connectionData = configured.value();
    }
}

void ConnectivityManager::set_websocket_ping_interval(std::int32_t ping_interval_s, std::int32_t pong_timeout_s) {
    if (this->websocket != nullptr && this->websocket->is_connected()) {
        this->websocket->set_websocket_ping_interval(ping_interval_s, pong_timeout_s);
    }
}

void ConnectivityManager::set_websocket_connected_callback(WebsocketConnectionCallback callback) {
    this->websocket_connected_callback = callback;
}

void ConnectivityManager::set_websocket_disconnected_callback(WebsocketConnectionCallback callback) {
    this->websocket_disconnected_callback = callback;
}

void ConnectivityManager::set_websocket_connection_failed_callback(WebsocketConnectionFailedCallback callback) {
    this->websocket_connection_failed_callback = callback;
}

void ConnectivityManager::set_configure_network_connection_profile_callback(
    ConfigureNetworkConnectionProfileCallback callback) {
    this->configure_network_connection_profile_callback = callback;
}

std::optional<NetworkConnectionProfile>
ConnectivityManager::get_network_connection_profile(const std::int32_t configuration_slot) const {
    auto state = this->m_state.handle();
    const auto is_usable_slot = [configuration_slot](const NetworkSlot& network_slot) {
        return network_slot.slot == configuration_slot && !network_slot.excluded;
    };
    std::optional<NetworkConnectionProfile> profile;
    if (const auto it = std::find_if(state->network_slots.begin(), state->network_slots.end(), is_usable_slot);
        it != state->network_slots.end()) {
        profile = it->profile;
    } else if (state->unlisted_fallback_slot.has_value() && is_usable_slot(*state->unlisted_fallback_slot)) {
        profile = state->unlisted_fallback_slot->profile;
    }
    if (profile.has_value() && !this->configuration.get_allow_security_level_zero_connections() &&
        profile->securityProfile == security::OCPP_1_6_ONLY_UNSECURED_TRANSPORT_WITHOUT_BASIC_AUTHENTICATION) {
        EVLOG_error << "security_profile 0 not officially allowed in OCPP 2.0.1, skipping profile";
        return std::nullopt;
    }
    return profile;
}

std::optional<std::int32_t>
ConnectivityManager::get_priority_from_configuration_slot(const int configuration_slot) const {
    auto state = this->m_state.handle();
    const auto slots = get_usable_slots(*state);
    const auto it = std::find(slots.begin(), slots.end(), configuration_slot);
    if (it != slots.end()) {
        // Index is iterator - begin iterator
        return it - slots.begin();
    }
    return std::nullopt;
}

std::optional<int> ConnectivityManager::get_active_network_configuration_slot() const {
    auto state = this->m_state.handle();
    const auto slots = get_usable_slots(*state);
    if (slots.empty()) {
        return std::nullopt;
    }
    const auto it = std::find(slots.begin(), slots.end(), state->active_slot);
    return it != slots.end() ? *it : slots.front();
}

std::optional<int> ConnectivityManager::get_configuration_slot_from_priority(const int priority) {
    auto state = this->m_state.handle();
    const auto slots = get_usable_slots(*state);
    if (priority < 0 || static_cast<std::size_t>(priority) >= slots.size()) {
        return std::nullopt;
    }
    return slots[static_cast<std::size_t>(priority)];
}

std::vector<int> ConnectivityManager::get_network_connection_slots() const {
    auto state = this->m_state.handle();
    return get_usable_slots(*state);
}

bool ConnectivityManager::is_websocket_connected() {
    return this->websocket != nullptr && this->websocket->is_connected();
}

std::chrono::time_point<std::chrono::steady_clock> ConnectivityManager::get_time_disconnected() const {
    return this->time_disconnected;
}

void ConnectivityManager::connect(std::optional<std::int32_t> network_profile_slot) {
    this->refresh_network_profiles();

    if (network_profile_slot.has_value() &&
        !this->get_network_connection_profile(network_profile_slot.value()).has_value()) {
        EVLOG_warning << "Could not find network connection profile belonging to configuration slot "
                      << network_profile_slot.value();
        return;
    }

    this->check_cache_for_invalid_security_profiles();
    std::optional<std::int32_t> configuration_slot = network_profile_slot;
    {
        auto state = this->m_state.handle();
        if (!configuration_slot.has_value()) {
            configuration_slot = state->dialed_profile.has_value() ? this->get_active_network_configuration_slot()
                                                                   : this->get_configuration_slot_from_priority(0);
        }
        state->pending_configuration_slot = configuration_slot;
    }

    this->wants_to_be_connected = true;
    if (this->websocket != nullptr && this->is_websocket_connected()) {
        if (!configuration_slot.has_value()) {
            EVLOG_warning << "No network connection slot can be dialed, keeping the current connection";
            return;
        }
        // After the websocket gets closed a reconnect will be triggered
        this->websocket->disconnect(WebsocketCloseReason::ServiceRestart);
    } else {
        this->try_connect_websocket();
    }
}

void ConnectivityManager::disconnect() {
    this->wants_to_be_connected = false;
    this->websocket_timer.stop();
    if (this->websocket != nullptr) {
        this->websocket->disconnect(WebsocketCloseReason::Normal);
    }
}

void ConnectivityManager::disarm_connection_callbacks() {
    std::lock_guard<std::mutex> lock(this->connection_callbacks_mutex);
    this->connection_callbacks_disarmed = true;
}

void ConnectivityManager::suppress_reconnect() {
    // Like disconnect() this clears the connect intent and cancels any pending reconnect timer, but
    // leaves the live socket open so queued messages can still flush. The websocket's own internal
    // retry loop reconnects independently on a peer-initiated close, so its suppression flag must
    // be armed as well (TC_B_45_CS).
    this->wants_to_be_connected = false;
    this->websocket_timer.stop();
    if (this->websocket != nullptr) {
        this->websocket->suppress_reconnect();
    }
}

void ConnectivityManager::confirm_successful_connection() {
    const auto dialed = this->get_dialed_profile();
    if (!dialed.has_value()) {
        EVLOG_warning << "confirm_successful_connection: no active configuration slot";
        return;
    }

    this->configuration.set_active_security_profile(dialed->connectionData.securityProfile,
                                                    VARIABLE_ATTRIBUTE_VALUE_SOURCE_INTERNAL);

    // Persist ActiveNetworkProfile on actual success, not at dial time: the persisted value then
    // means "profile in use", which is also what the B10.FR.07 fallback seed and the B09 readers
    // (per-slot Identity / MessageTimeout / SetVariables gating) assume.
    this->configuration.set_active_network_profile_slot(dialed->configurationSlot,
                                                        VARIABLE_ATTRIBUTE_VALUE_SOURCE_INTERNAL);

    this->record_successful_connection();

    this->remove_network_connection_profiles_below_actual_security_profile();
    this->check_cache_for_invalid_security_profiles();
}

void ConnectivityManager::record_successful_connection() {
    const auto dialed = this->get_dialed_profile();
    if (!dialed.has_value()) {
        EVLOG_warning << "record_successful_connection: no active configuration slot";
        return;
    }

    // Remember the slot of the last successful connection (B10.FR.07) and clear the fallback state.
    auto state = this->m_state.handle();
    state->last_successful_slot = dialed->configurationSlot;
    state->failed_slots_since_success = 0;
    state->in_fallback = false;
}

void ConnectivityManager::try_connect_websocket() {
    // Check the cache runtime since security profile might change async
    this->check_cache_for_invalid_security_profiles();

    std::optional<std::int32_t> selected_slot;
    {
        auto state = this->m_state.handle();
        state->restart_slot_selection = false;
        selected_slot = state->pending_configuration_slot.has_value() ? state->pending_configuration_slot
                                                                      : this->get_active_network_configuration_slot();
    }
    if (!selected_slot.has_value()) {
        EVLOG_warning << "No network connection slot can be dialed, reading the network configuration again in "
                      << NO_USABLE_SLOT_DELAY.count() << " s";
        this->retry_with_next_slot(std::nullopt, NO_USABLE_SLOT_DELAY);
        return;
    }

    try {
        if (this->open_websocket(selected_slot.value())) {
            return;
        }
    } catch (const std::exception& e) {
        // Usually runs on the timer thread, where an exception would end the process
        EVLOG_error << "Could not connect with configurationSlot " << selected_slot.value() << ": " << e.what();
    }
    this->retry_with_next_slot(selected_slot, WEBSOCKET_INIT_DELAY);
}

bool ConnectivityManager::open_websocket(const std::int32_t configuration_slot_to_set) {
    const std::optional<int> priority_to_set = this->get_priority_from_configuration_slot(configuration_slot_to_set);
    const auto network_connection_profile = this->get_network_connection_profile(configuration_slot_to_set);
    // Not const as the iface member can be set by the configure network connection profile callback
    auto connection_options = this->get_ws_connection_options(configuration_slot_to_set);
    bool can_use_connection_profile = true;

    if (!network_connection_profile.has_value() || !priority_to_set.has_value()) {
        EVLOG_warning << "No network connection profile configured for " << configuration_slot_to_set;
        can_use_connection_profile = false;
    } else if (!connection_options.has_value()) {
        EVLOG_warning << "Connection profile configured for " << configuration_slot_to_set << " failed: not valid URL";
        can_use_connection_profile = false;
    } else if (connection_options->security_profile != network_connection_profile->securityProfile ||
               !is_same_csms(this->configuration.read_network_connection_profile(configuration_slot_to_set),
                             network_connection_profile.value())) {
        // The options are read after the profile that was checked against the minimum security profile
        EVLOG_warning << "NetworkConfiguration slot " << configuration_slot_to_set << " changed while it was selected";
        can_use_connection_profile = false;
    } else if (this->configure_network_connection_profile_callback.has_value()) {
        std::optional<ConfigNetworkResult> config = handle_configure_network_connection_profile_callback(
            configuration_slot_to_set, network_connection_profile.value());
        if (config.has_value() && config->success) {
            connection_options->iface = config->interface_address;
        } else {
            EVLOG_debug << "Could not use config slot " << configuration_slot_to_set;
            can_use_connection_profile = false;
        }
    }

    if (!can_use_connection_profile) {
        return false;
    }

    {
        auto state = this->m_state.handle();
        state->pending_configuration_slot.reset();
        state->active_slot = configuration_slot_to_set;
        SetNetworkProfileRequest dialed;
        dialed.configurationSlot = configuration_slot_to_set;
        dialed.connectionData = network_connection_profile.value();
        state->dialed_profile = dialed;
    }

    if (connection_options->security_profile ==
        security::OCPP_1_6_ONLY_UNSECURED_TRANSPORT_WITHOUT_BASIC_AUTHENTICATION) {
        EVLOG_warning << "Using insecure security profile 0 without authentication";
    }

    // priority_to_set is the 0-indexed position into NetworkConfigurationPriority; log it as 1-indexed
    // for human-readable parity with how the priority list is described in the OCPP spec and configs.
    EVLOG_info << "Open websocket with NetworkConfigurationPriority: " << priority_to_set.value() + 1
               << " which is configurationSlot " << configuration_slot_to_set;

    if (this->websocket == nullptr) {
        this->websocket = std::make_unique<Websocket>(connection_options.value(), this->evse_security, this->logging);

        this->websocket->register_connected_callback(
            [this](OcppProtocolVersion protocol) { this->on_websocket_connected(protocol); });
        this->websocket->register_disconnected_callback([this]() { this->on_websocket_disconnected(); });
        this->websocket->register_stopped_connecting_callback(
            [this](ocpp::WebsocketCloseReason reason) { this->on_websocket_stopped_connecting(reason); });
    } else {
        this->websocket->set_connection_options(connection_options.value());
    }

    // Attach external callbacks everytime since they might have changed
    if (websocket_connection_failed_callback.has_value()) {
        this->websocket->register_connection_failed_callback(websocket_connection_failed_callback.value());
    }

    this->websocket->register_message_callback([this](const std::string& message) { this->message_callback(message); });

    this->websocket->start_connecting();
    return true;
}

void ConnectivityManager::retry_with_next_slot(std::optional<std::int32_t> failed_slot,
                                               std::chrono::milliseconds delay) {
    if (!this->wants_to_be_connected) {
        return;
    }
    this->websocket_timer.timeout(
        [this, failed_slot] {
            this->refresh_network_profiles();
            {
                auto state = this->m_state.handle();
                const auto next_slot = state->restart_slot_selection || !failed_slot.has_value()
                                           ? this->get_configuration_slot_from_priority(0)
                                           : this->get_next_configuration_slot(failed_slot.value());
                if (next_slot.has_value()) {
                    state->pending_configuration_slot = next_slot.value();
                }
            }
            this->try_connect_websocket();
        },
        delay);
}

std::optional<ConfigNetworkResult>
ConnectivityManager::handle_configure_network_connection_profile_callback(int slot,
                                                                          const NetworkConnectionProfile& profile) {
    if (!this->configure_network_connection_profile_callback.has_value()) {
        return std::nullopt;
    }

    std::future<ConfigNetworkResult> config_status =
        this->configure_network_connection_profile_callback.value()(slot, profile);
    const std::int32_t config_timeout =
        this->configuration.get_network_config_timeout().value_or(default_network_config_timeout_seconds);

    if (config_status.wait_for(std::chrono::seconds(config_timeout)) == std::future_status::ready) {
        return config_status.get();
    }

    EVLOG_warning << "Timeout configuring config slot: " << slot;
    return std::nullopt;
}

std::optional<int> ConnectivityManager::get_next_configuration_slot(std::int32_t configuration_slot) {
    auto state = this->m_state.handle();
    const auto slots = get_usable_slots(*state);
    if (slots.empty()) {
        return std::nullopt;
    }
    if (slots.size() > 1) {
        EVLOG_info << "Switching to next network configuration priority";
    }
    const auto it = std::find(slots.begin(), slots.end(), configuration_slot);
    if (it == slots.end()) {
        return slots.front();
    }
    const auto next = std::next(it);
    return next != slots.end() ? *next : slots.front();
}

bool ConnectivityManager::send_to_websocket(const std::string& message) {
    if (this->websocket == nullptr) {
        return false;
    }

    return this->websocket->send(message);
}

void ConnectivityManager::on_network_disconnected(OCPPInterfaceEnum ocpp_interface) {
    const auto dialed = this->get_dialed_profile();
    if (!dialed.has_value()) {
        EVLOG_warning << "Network disconnected. No network connection profile configured";
        return;
    }
    if (ocpp_interface == dialed->connectionData.ocppInterface && this->websocket != nullptr) {
        // Since there is no connection anymore: disconnect the websocket, the manager will try to connect with the next
        // available network connection profile as we enable reconnects.
        this->websocket->disconnect(ocpp::WebsocketCloseReason::GoingAway);
    }
}

void ConnectivityManager::on_charging_station_certificate_changed() {
    if (this->websocket != nullptr) {
        // After the websocket gets closed a reconnect will be triggered
        this->websocket->disconnect(WebsocketCloseReason::ServiceRestart);
    }
}

std::optional<std::string> ConnectivityManager::read_everest_version() const {
    const fs::path version_file_path = this->share_path.parent_path().parent_path() / "version_information.txt";
    if (!fs::exists(version_file_path)) {
        return std::nullopt;
    }
    std::ifstream ifs(version_file_path);
    std::string version;
    std::getline(ifs, version);
    std::string trimmed_version = ocpp::trim_string(version);
    trimmed_version.erase(std::remove(trimmed_version.begin(), trimmed_version.end(), '\n'), trimmed_version.end());
    if (trimmed_version.empty()) {
        return std::nullopt;
    }
    return trimmed_version;
}

std::optional<WebsocketConnectionOptions>
ConnectivityManager::get_ws_connection_options(const std::int32_t configuration_slot) {
    auto opts = this->configuration.get_websocket_connection_options(configuration_slot);
    if (opts.has_value()) {
        if (auto version = this->read_everest_version(); version.has_value()) {
            opts->everest_version = std::move(*version);
        }
    }
    return opts;
}

void ConnectivityManager::on_websocket_connected(OcppProtocolVersion protocol) {
    this->connected_ocpp_version = protocol;
    const auto dialed = this->get_dialed_profile();
    if (!dialed.has_value()) {
        EVLOG_warning << "on_websocket_connected: no active configuration slot";
        return;
    }
    const auto configuration_slot = dialed->configurationSlot;
    const auto& network_connection_profile = dialed->connectionData;

    // Write negotiated OcppVersion to the per-slot NetworkConfiguration DM variable (B09)
    if (protocol != OcppProtocolVersion::Unknown) {
        std::string version_str;
        switch (protocol) {
        case OcppProtocolVersion::v201:
            version_str = "OCPP201";
            break;
        case OcppProtocolVersion::v21:
            version_str = "OCPP21";
            break;
        case OcppProtocolVersion::v16:
        case OcppProtocolVersion::Unknown:
            break;
        }
        if (!version_str.empty()) {
            this->configuration.set_per_slot_ocpp_version(configuration_slot, version_str,
                                                          VARIABLE_ATTRIBUTE_VALUE_SOURCE_INTERNAL);
        }
    }
    this->configuration.set_security_ctrl_security_profile(network_connection_profile.securityProfile,
                                                           VARIABLE_ATTRIBUTE_VALUE_SOURCE_INTERNAL);
    if (network_connection_profile.identity.has_value()) {
        this->configuration.set_security_ctrl_identity(network_connection_profile.identity.value(),
                                                       VARIABLE_ATTRIBUTE_VALUE_SOURCE_INTERNAL);
    }

    {
        std::lock_guard<std::mutex> lock(this->connection_callbacks_mutex);
        if (!this->connection_callbacks_disarmed and this->websocket_connected_callback.has_value()) {
            this->websocket_connected_callback.value()(configuration_slot, network_connection_profile,
                                                       this->connected_ocpp_version);
        }
    }
    this->time_disconnected = std::chrono::time_point<std::chrono::steady_clock>();

    // A successful websocket connection ends the reconnection sequence: reset the OCPP part 4 section 5.3
    // backoff so the next reconnect (if any) starts again at RetryBackOffWaitMinimum. Mirrors how
    // WebsocketBase resets its own connection_attempts on connect.
    {
        auto state = this->m_state.handle();
        state->reconnect_attempts = 0;
        state->reconnect_backoff_ms = 0;
    }
}

void ConnectivityManager::mark_disconnected_at_now() {
    auto expected = std::chrono::time_point<std::chrono::steady_clock>{};
    this->time_disconnected.compare_exchange_strong(expected, std::chrono::steady_clock::now());
}

void ConnectivityManager::on_websocket_disconnected() {
    this->mark_disconnected_at_now();
    const auto dialed = this->get_dialed_profile();
    if (!dialed.has_value()) {
        return;
    }

    std::lock_guard<std::mutex> lock(this->connection_callbacks_mutex);
    if (!this->connection_callbacks_disarmed and this->websocket_disconnected_callback.has_value()) {
        this->websocket_disconnected_callback.value()(dialed->configurationSlot, dialed->connectionData,
                                                      this->connected_ocpp_version);
    }
}

void ConnectivityManager::on_websocket_stopped_connecting(ocpp::WebsocketCloseReason reason) {
    const auto active_slot = this->get_active_network_configuration_slot();
    if (active_slot.has_value()) {
        const auto priority = this->get_priority_from_configuration_slot(active_slot.value());
        EVLOG_warning << "Closed websocket of NetworkConfigurationPriority: " << priority.value_or(0) + 1
                      << " which is configurationSlot " << active_slot.value();
    } else {
        EVLOG_warning << "Closed websocket (no active configuration slot)";
    }

    if (this->wants_to_be_connected) {
        // A stopped-connecting event means the active slot exhausted its per-profile attempts, so
        // the OCPP part 4 section 5.3 backoff between re-dials applies here. A ServiceRestart is an
        // intentional close, not a failed reconnect, so it does not grow the backoff.
        std::chrono::milliseconds delay = WEBSOCKET_INIT_DELAY;
        if (reason != WebsocketCloseReason::ServiceRestart) {
            const auto current = get_active_network_configuration_slot();
            if (current.has_value()) {
                auto state = this->m_state.handle();
                delay = this->advance_reconnect_backoff(*state, current.value());
            }
        }

        this->websocket_timer.timeout(
            [this, reason] {
                this->refresh_network_profiles();
                if (reason != WebsocketCloseReason::ServiceRestart) {
                    const auto current = get_active_network_configuration_slot();
                    auto state = this->m_state.handle();
                    if (state->restart_slot_selection) {
                        // The exhausted attempts say nothing about the changed configuration
                        state->pending_configuration_slot = this->get_configuration_slot_from_priority(0);
                    } else if (current.has_value()) {
                        // Each stopped-connecting event means the active slot exhausted its attempts.
                        if (!state->in_fallback) {
                            state->failed_slots_since_success += 1;
                        }
                        const auto slots = get_usable_slots(*state);
                        auto selection =
                            select_next_network_slot(slots, current.value(), state->failed_slots_since_success,
                                                     state->last_successful_slot, state->in_fallback);
                        if (selection.has_value() && selection->is_fallback &&
                            !this->ensure_fallback_slot_is_usable(*state, selection->slot)) {
                            state->last_successful_slot.reset();
                            state->in_fallback = false;
                            selection = select_next_network_slot(
                                slots, current.value(), state->failed_slots_since_success, std::nullopt, false);
                        }
                        if (selection.has_value()) {
                            if (selection->is_fallback) {
                                EVLOG_info << "All network profiles exhausted, falling back to last successful "
                                              "configurationSlot "
                                           << selection->slot;
                                state->in_fallback = true;
                            }
                            state->pending_configuration_slot = selection->slot;
                        }
                    }
                }
                this->try_connect_websocket();
            },
            delay);
    }
}

std::chrono::milliseconds ConnectivityManager::advance_reconnect_backoff(NetworkProfileCacheState& state,
                                                                         std::int32_t slot) {
    // Combined section 5.3 schedule: two counters cooperate. WebsocketBase runs the backoff for the
    // per-profile internal retries (up to NetworkProfileConnectionAttempts, its connection_attempts
    // resets to 1 on each start_connecting). This CM-side counter runs the backoff between the
    // cross-profile / fallback re-dials that happen after a profile exhausts its internal attempts,
    // and resets to 0 only on a confirmed successful connection. The intended combined effect is a
    // monotonically non-decreasing wait across a full reconnection sequence until success.
    int wait_minimum_s = 0;
    int repeat_times = 0;
    int random_range_s = 0;
    if (const auto opts = this->get_ws_connection_options(slot); opts.has_value()) {
        wait_minimum_s = opts->retry_backoff_wait_minimum_s;
        repeat_times = opts->retry_backoff_repeat_times;
        random_range_s = opts->retry_backoff_random_range_s;
    }

    // The counter is reset only on a successful connection, not when switching profiles: resetting
    // per profile switch would let a station cycle profiles and re-dial with no backoff (TC_B_49_CS).
    state.reconnect_attempts += 1;
    state.reconnect_backoff_ms = get_reconnect_backoff_ms(state.reconnect_attempts, state.reconnect_backoff_ms,
                                                          wait_minimum_s, repeat_times, random_range_s);

    return std::max<std::chrono::milliseconds>(WEBSOCKET_INIT_DELAY,
                                               std::chrono::milliseconds(state.reconnect_backoff_ms));
}

bool ConnectivityManager::ensure_fallback_slot_is_usable(NetworkProfileCacheState& state, std::int32_t slot) {
    const auto slots = get_usable_slots(state);
    if (std::find(slots.begin(), slots.end(), slot) != slots.end()) {
        return true;
    }
    const auto profile = this->configuration.read_network_connection_profile(slot);
    if (!profile.has_value()) {
        EVLOG_warning << "Fallback slot " << slot << " has no stored network connection profile";
        return false;
    }
    if (profile->securityProfile < this->get_minimum_security_profile()) {
        EVLOG_warning << "Fallback slot " << slot << " has an insufficient security profile";
        return false;
    }
    state.unlisted_fallback_slot = NetworkSlot{slot, profile};
    return true;
}

bool ConnectivityManager::is_same_configuration(const std::vector<NetworkSlot>& lhs,
                                                const std::vector<NetworkSlot>& rhs) {
    return std::equal(lhs.begin(), lhs.end(), rhs.begin(), rhs.end(), [](const NetworkSlot& a, const NetworkSlot& b) {
        if (a.slot != b.slot || a.profile.has_value() != b.profile.has_value()) {
            return false;
        }
        if (!a.profile.has_value()) {
            return true;
        }
        // libocpp writes the negotiated OcppVersion to the slot on every connect, which does not change what is dialed
        auto profile = a.profile.value();
        profile.ocppVersion = b.profile->ocppVersion;
        return json(profile) == json(b.profile.value());
    });
}

std::vector<std::int32_t> ConnectivityManager::get_usable_slots(const NetworkProfileCacheState& state) {
    std::vector<std::int32_t> slots;
    for (const auto& network_slot : state.network_slots) {
        if (!network_slot.excluded) {
            slots.push_back(network_slot.slot);
        }
    }
    if (state.unlisted_fallback_slot.has_value() && !state.unlisted_fallback_slot->excluded) {
        slots.push_back(state.unlisted_fallback_slot->slot);
    }
    return slots;
}

std::vector<ConnectivityManager::NetworkSlot> ConnectivityManager::read_network_slots() const {
    std::vector<NetworkSlot> network_slots;
    for (const std::string& str : ocpp::split_string(this->configuration.get_network_configuration_priority(), ',')) {
        int slot = 0;
        try {
            slot = std::stoi(str);
        } catch (const std::exception& e) {
            EVLOG_warning << "Skipping non-integer token '" << str << "' in NetworkConfigurationPriority: " << e.what();
            continue;
        }
        network_slots.push_back({slot, this->configuration.read_network_connection_profile(slot)});
    }
    return network_slots;
}

void ConnectivityManager::refresh_network_profiles() {
    try {
        auto network_slots = this->read_network_slots();
        auto state = this->m_state.handle();
        if (is_same_configuration(state->network_slots, network_slots)) {
            return;
        }
        EVLOG_info << "The network configuration changed, using it for the next connection attempt";
        this->cache_network_slots(std::move(network_slots));
    } catch (const std::exception& e) {
        EVLOG_error << "Failed to refresh network profiles: " << e.what();
    }
}

std::int32_t ConnectivityManager::get_minimum_security_profile() const {
    const auto reported = this->configuration.get_security_profile();
    auto state = this->m_state.handle();
    std::optional<std::int32_t> highest;
    for (const auto& network_slot : state->network_slots) {
        if (!network_slot.profile.has_value()) {
            // Its security profile is unknown, for example while its owner changes it
            return reported;
        }
        highest = std::max(highest.value_or(0), network_slot.profile->securityProfile);
    }
    return std::min(reported, highest.value_or(reported));
}

std::optional<SetNetworkProfileRequest> ConnectivityManager::get_dialed_profile() const {
    auto state = this->m_state.handle();
    if (state->dialed_profile.has_value()) {
        return state->dialed_profile;
    }
    const auto slot = this->get_active_network_configuration_slot();
    if (!slot.has_value()) {
        return std::nullopt;
    }
    const auto profile = this->get_network_connection_profile(slot.value());
    if (!profile.has_value()) {
        return std::nullopt;
    }
    SetNetworkProfileRequest active;
    active.configurationSlot = slot.value();
    active.connectionData = profile.value();
    return active;
}

void ConnectivityManager::cache_network_slots(std::vector<NetworkSlot> network_slots) {
    auto state = this->m_state.handle();

    // A fallback selection derived from the replaced slots is stale. last_successful_slot is kept as the fallback seed.
    state->in_fallback = false;
    state->failed_slots_since_success = 0;
    state->unlisted_fallback_slot.reset();

    if (!is_same_configuration(state->network_slots, network_slots)) {
        state->restart_slot_selection = true;
    }
    // No slot is excluded until check_cache_for_invalid_security_profiles(), which runs before every attempt
    state->network_slots = std::move(network_slots);
    if (!state->active_slot.has_value() && !state->network_slots.empty()) {
        state->active_slot = state->network_slots.front().slot;
    }

    this->warn_if_all_security_level_zero_locked(*state);
}

void ConnectivityManager::warn_if_all_security_level_zero_locked(const NetworkProfileCacheState& state) const {
    if (this->configuration.get_allow_security_level_zero_connections()) {
        return;
    }
    bool any_profile = false;
    for (const auto& network_slot : state.network_slots) {
        if (!network_slot.profile.has_value()) {
            continue;
        }
        if (network_slot.profile->securityProfile !=
            security::OCPP_1_6_ONLY_UNSECURED_TRANSPORT_WITHOUT_BASIC_AUTHENTICATION) {
            return;
        }
        any_profile = true;
    }
    if (any_profile) {
        EVLOG_error << "All profiles configured have security_profile 0 which is not officially allowed in OCPP 2.0.1";
    }
}

void ConnectivityManager::reload_network_profiles() {
    try {
        this->cache_network_slots(this->read_network_slots());
    } catch (const std::exception& e) {
        EVLOG_error << "Failed to reload network profiles: " << e.what();
    }
}

bool ConnectivityManager::set_network_profile(const int32_t slot, const NetworkConnectionProfile& profile,
                                              const std::string& source) {
    // B09.FR.18: each slot's per-slot Identity / BasicAuthPassword is independent. Do not inherit
    // from the currently-active slot — when the incoming profile omits a per-slot value, reads on
    // the new slot fall back to SecurityCtrlr globals per B09.FR.16.
    // A failed write restores the slot, but the cache is reloaded either way so it matches what the slot holds.
    const bool written = this->configuration.write_network_connection_profile(slot, profile, source);

    try {
        this->cache_network_slots(this->read_network_slots());
    } catch (const std::exception& e) {
        EVLOG_error << "Failed to refresh network profiles after set_network_profile: " << e.what();
    }
    return written;
}

void ConnectivityManager::check_cache_for_invalid_security_profiles() {
    const auto minimum = this->get_minimum_security_profile();

    auto state = this->m_state.handle();
    const auto before_slot = state->pending_configuration_slot.has_value()
                                 ? state->pending_configuration_slot
                                 : this->get_active_network_configuration_slot();

    const auto exclude_if_invalid = [this, minimum](NetworkSlot& network_slot) {
        const auto profile = this->get_network_connection_profile(network_slot.slot);
        network_slot.excluded = !profile.has_value() || profile->securityProfile < minimum;
    };
    std::for_each(state->network_slots.begin(), state->network_slots.end(), exclude_if_invalid);
    if (state->unlisted_fallback_slot.has_value()) {
        exclude_if_invalid(*state->unlisted_fallback_slot);
    }

    if (get_usable_slots(*state).empty()) {
        state->pending_configuration_slot.reset();
        EVLOG_warning << "No network connection slot is usable with security profile " << minimum << " or higher";
        return;
    }
    if (before_slot.has_value() && !this->get_priority_from_configuration_slot(before_slot.value()).has_value()) {
        state->pending_configuration_slot = this->get_next_configuration_slot(before_slot.value());
    }
}

void ConnectivityManager::remove_network_connection_profiles_below_actual_security_profile() {
    const auto security_level = this->get_minimum_security_profile();

    std::vector<std::int32_t> removed_slots;
    {
        auto state = this->m_state.handle();
        const auto remove_if_below_minimum = [&removed_slots, security_level](NetworkSlot& network_slot) {
            if (!network_slot.excluded && network_slot.profile.has_value() &&
                network_slot.profile->securityProfile < security_level) {
                network_slot.excluded = true;
                removed_slots.push_back(network_slot.slot);
            }
        };
        std::for_each(state->network_slots.begin(), state->network_slots.end(), remove_if_below_minimum);
        if (state->unlisted_fallback_slot.has_value()) {
            remove_if_below_minimum(*state->unlisted_fallback_slot);
        }
    }
    if (removed_slots.empty()) {
        return;
    }

    // Clear per-slot DM variables to prevent re-injection via SetVariables; done outside the state
    // lock because DeviceModel has its own synchronization.
    for (const auto slot : removed_slots) {
        this->configuration.clear_network_connection_profile(slot);
    }

    // Rebuild and persist NetworkConfigurationPriority from remaining slots
    std::string new_priority;
    {
        auto state = this->m_state.handle();
        for (const auto slot : get_usable_slots(*state)) {
            if (!new_priority.empty()) {
                new_priority += ',';
            }
            new_priority += std::to_string(slot);
        }
    }

    this->configuration.set_network_configuration_priority(new_priority, VARIABLE_ATTRIBUTE_VALUE_SOURCE_INTERNAL);
}

} // namespace ocpp
