// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include "gmock/gmock.h"

#include "ocpp/v2/evse.hpp"

namespace ocpp::v2 {
class EvseMock : public EvseInterface {
public:
    MOCK_METHOD(std::int32_t, get_id, (), (const));
    MOCK_METHOD(std::uint32_t, get_number_of_connectors, (), (const));
    MOCK_METHOD(bool, does_connector_exist, (CiString<20> connector_type), (const));
    MOCK_METHOD(std::optional<ConnectorStatusEnum>, get_connector_status, (std::optional<CiString<20>> connector_type));
    MOCK_METHOD(void, open_transaction,
                (const std::string& transaction_id, const std::int32_t connector_id, const DateTime& timestamp,
                 const MeterValue& meter_start, const std::optional<IdToken>& id_token,
                 const std::optional<IdToken>& group_id_token, const std::optional<std::int32_t> reservation_id,
                 ChargingStateEnum charging_state));
    MOCK_METHOD(void, close_transaction,
                (const DateTime& timestamp, const MeterValue& meter_stop, const ReasonEnum& reason));
    MOCK_METHOD(bool, resume_transaction, (const ChargingStateEnum charging_state));
    MOCK_METHOD(void, start_checking_max_energy_on_invalid_id, ());
    MOCK_METHOD(bool, has_active_transaction, (), (const));
    MOCK_METHOD(bool, has_active_transaction, (std::int32_t connector_id), (const));
    MOCK_METHOD(void, release_transaction, ());
    MOCK_METHOD(std::unique_ptr<EnhancedTransaction>&, get_transaction, ());
    MOCK_METHOD(void, submit_event, (const std::int32_t connector_id, ConnectorEvent event));
    MOCK_METHOD(void, on_meter_value, (const MeterValue& meter_value));
    MOCK_METHOD(MeterValue, get_meter_value, ());
    MOCK_METHOD(MeterValue, get_idle_meter_value, ());
    MOCK_METHOD(void, clear_idle_meter_values, ());
    MOCK_METHOD(Connector*, get_connector, (std::int32_t connector_id), (const));
    MOCK_METHOD(OperationalStatusEnum, get_effective_operational_status, ());
    MOCK_METHOD(void, set_evse_operative_status, (OperationalStatusEnum new_status, bool persist));
    MOCK_METHOD(void, set_connector_operative_status,
                (std::int32_t connector_id, OperationalStatusEnum new_status, bool persist));
    MOCK_METHOD(void, restore_connector_operative_status, (std::int32_t connector_id));
    MOCK_METHOD(OperationalStatusEnum, get_connector_effective_operational_status, (const std::int32_t connector_id));
    MOCK_METHOD(CurrentPhaseType, get_current_phase_type, ());
    MOCK_METHOD(void, set_meter_value_pricing_triggers,
                (std::optional<double> trigger_metervalue_on_power_kw,
                 std::optional<double> trigger_metervalue_on_energy_kwh,
                 std::optional<DateTime> trigger_metervalue_at_time,
                 std::function<void(const std::vector<MeterValue>& meter_values)> send_metervalue_function,
                 boost::asio::io_context& io_context));
};
} // namespace ocpp::v2
