// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include "gmock/gmock.h"

#include <ocpp/common/connectivity_manager.hpp>

namespace ocpp {
class ConnectivityManagerMock : public ocpp::ConnectivityManagerInterface {
public:
    MOCK_METHOD(void, set_message_callback, (const std::function<void(const std::string& message)>& callback));
    MOCK_METHOD(void, set_logging, (std::shared_ptr<MessageLogging> logging));
    MOCK_METHOD(void, set_websocket_authorization_key, (const std::string& authorization_key));
    MOCK_METHOD(void, set_websocket_connection_options, (const WebsocketConnectionOptions& connection_options));
    MOCK_METHOD(void, set_websocket_connection_options_without_reconnect, ());
    MOCK_METHOD(void, set_websocket_ping_interval, (std::int32_t ping_interval_s, std::int32_t pong_timeout_s));
    MOCK_METHOD(void, set_websocket_connected_callback, (WebsocketConnectionCallback callback));
    MOCK_METHOD(void, set_websocket_disconnected_callback, (WebsocketConnectionCallback callback));
    MOCK_METHOD(void, set_websocket_connection_failed_callback, (WebsocketConnectionFailedCallback callback));
    MOCK_METHOD(void, set_configure_network_connection_profile_callback,
                (ConfigureNetworkConnectionProfileCallback callback));
    MOCK_METHOD(std::optional<ocpp::v2::NetworkConnectionProfile>, get_network_connection_profile,
                (const std::int32_t configuration_slot), (const));
    MOCK_METHOD(std::optional<std::int32_t>, get_priority_from_configuration_slot, (const int configuration_slot),
                (const));
    MOCK_METHOD(std::vector<int>, get_network_connection_slots, (), (const));
    MOCK_METHOD(bool, is_websocket_connected, ());
    MOCK_METHOD(std::optional<int>, get_active_network_configuration_slot, (), (const, override));
    MOCK_METHOD(std::chrono::time_point<std::chrono::steady_clock>, get_time_disconnected, (), (const));
    MOCK_METHOD(void, connect, (std::optional<std::int32_t> network_profile_slot));
    MOCK_METHOD(void, disconnect, ());
    MOCK_METHOD(void, disarm_connection_callbacks, ());
    MOCK_METHOD(void, suppress_reconnect, ());
    MOCK_METHOD(bool, send_to_websocket, (const std::string& message));
    MOCK_METHOD(void, on_network_disconnected, (ocpp::v2::OCPPInterfaceEnum ocpp_interface));
    MOCK_METHOD(void, on_charging_station_certificate_changed, ());
    MOCK_METHOD(void, on_security_policy_changed, ());
    MOCK_METHOD(void, cancel_security_policy_change, ());
    MOCK_METHOD(void, set_security_policy_changed_callback, (SecurityPolicyChangedCallback callback));
    MOCK_METHOD(void, confirm_successful_connection, ());
    MOCK_METHOD(void, record_successful_connection, ());
    MOCK_METHOD(void, reload_network_profiles, ());
    MOCK_METHOD(bool, set_network_profile,
                (int32_t slot, const ocpp::v2::NetworkConnectionProfile& profile, const std::string& source));
};
} // namespace ocpp
