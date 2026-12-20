// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "resume_policy.hpp"

#include <algorithm>

namespace ocpp_multi::resume_policy {

namespace {
bool restart_caused_by_station(const ocpp::v2::BootReasonEnum boot_reason) {
    switch (boot_reason) {
    case ocpp::v2::BootReasonEnum::PowerUp:
    case ocpp::v2::BootReasonEnum::Unknown:
        return false;
    case ocpp::v2::BootReasonEnum::ApplicationReset:
    case ocpp::v2::BootReasonEnum::FirmwareUpdate:
    case ocpp::v2::BootReasonEnum::LocalReset:
    case ocpp::v2::BootReasonEnum::RemoteReset:
    case ocpp::v2::BootReasonEnum::ScheduledReset:
    case ocpp::v2::BootReasonEnum::Triggered:
    case ocpp::v2::BootReasonEnum::Watchdog:
        return true;
    }
    return false;
}
} // namespace

bool TransactionResumptionPolicy::operator==(const TransactionResumptionPolicy& other) const {
    return allow_resumption == other.allow_resumption and allow_energy_transfer == other.allow_energy_transfer and
           max_outage_s == other.max_outage_s and random_delay_range_s == other.random_delay_range_s;
}

TransactionResumptionPolicy ocpp21_policy(const int resumption_timeout_s, const bool allow_energy_transfer,
                                          const int random_range_s) {
    TransactionResumptionPolicy policy;
    policy.allow_resumption = resumption_timeout_s > 0;
    policy.allow_energy_transfer = allow_energy_transfer;
    policy.max_outage_s = std::max(resumption_timeout_s, 0);
    policy.random_delay_range_s = std::max(random_range_s, 0);
    return policy;
}

TransactionResumptionPolicy resume_transactions_on_boot_policy(const bool resume_transactions_on_boot) {
    TransactionResumptionPolicy policy;
    policy.allow_resumption = resume_transactions_on_boot;
    policy.allow_energy_transfer = true;
    return policy;
}

std::optional<TransactionResumptionPolicy>
policy_for_ocpp_version(const std::optional<TransactionResumptionPolicy>& ocpp21,
                        const TransactionResumptionPolicy& resume_transactions_on_boot,
                        const ocpp::OcppProtocolVersion connected,
                        const std::vector<ocpp::OcppProtocolVersion>& supported) {
    if (not ocpp21.has_value() or ocpp21.value() == resume_transactions_on_boot) {
        return resume_transactions_on_boot;
    }
    if (connected == ocpp::OcppProtocolVersion::v21) {
        return ocpp21;
    }
    if (connected != ocpp::OcppProtocolVersion::Unknown) {
        return resume_transactions_on_boot;
    }
    const auto supports = [&supported](const ocpp::OcppProtocolVersion version) {
        return std::find(supported.begin(), supported.end(), version) != supported.end();
    };
    if (not supports(ocpp::OcppProtocolVersion::v21)) {
        return resume_transactions_on_boot;
    }
    if (supports(ocpp::OcppProtocolVersion::v201)) {
        return std::nullopt;
    }
    return ocpp21;
}

bool report_tx_resumed(const ocpp::OcppProtocolVersion connected, const bool resumption_timeout_has_value) {
    if (connected == ocpp::OcppProtocolVersion::Unknown) {
        return resumption_timeout_has_value;
    }
    return connected == ocpp::OcppProtocolVersion::v21;
}

ocpp::v2::ReasonEnum stop_reason_after_restart(const ocpp::v2::BootReasonEnum boot_reason,
                                               const std::optional<ocpp::v2::ReasonEnum> reported) {
    if (reported == ocpp::v2::ReasonEnum::Other or reported == ocpp::v2::ReasonEnum::EVDisconnected or
        reported == ocpp::v2::ReasonEnum::Reboot) {
        return reported.value();
    }
    return restart_caused_by_station(boot_reason) ? ocpp::v2::ReasonEnum::Reboot : ocpp::v2::ReasonEnum::PowerLoss;
}

ocpp::v2::TriggerReasonEnum trigger_reason_after_restart() {
    return ocpp::v2::TriggerReasonEnum::AbnormalCondition;
}

ocpp::v2::MeterValue end_meter_value(const std::optional<ocpp::v2::MeterValue>& reading,
                                     const ocpp::DateTime& end_time) {
    ocpp::v2::MeterValue meter_value = reading.value_or(ocpp::v2::MeterValue{});
    meter_value.timestamp = end_time;
    for (auto& sampled_value : meter_value.sampledValue) {
        sampled_value.context = ocpp::v2::ReadingContextEnum::Transaction_End;
    }
    return meter_value;
}

std::optional<ocpp::v2::MeterValue>
signed_interruption_values(const float energy_import_Wh, const ocpp::DateTime& timestamp,
                           const std::optional<ocpp::v2::SignedMeterValue>& interrupted_start,
                           const std::optional<ocpp::v2::SignedMeterValue>& interrupted) {
    ocpp::v2::MeterValue meter_value;
    meter_value.timestamp = timestamp;
    const auto add = [&meter_value, energy_import_Wh](const ocpp::v2::ReadingContextEnum context,
                                                      const ocpp::v2::SignedMeterValue& signed_meter_value) {
        ocpp::v2::SampledValue sampled_value;
        sampled_value.value = energy_import_Wh;
        sampled_value.measurand = ocpp::v2::MeasurandEnum::Energy_Active_Import_Register;
        sampled_value.context = context;
        ocpp::v2::UnitOfMeasure unit;
        unit.unit = "Wh";
        sampled_value.unitOfMeasure = unit;
        sampled_value.signedMeterValue = signed_meter_value;
        meter_value.sampledValue.push_back(sampled_value);
    };
    if (interrupted_start.has_value()) {
        add(ocpp::v2::ReadingContextEnum::Transaction_Begin, interrupted_start.value());
    }
    if (interrupted.has_value()) {
        add(ocpp::v2::ReadingContextEnum::Interruption_Begin, interrupted.value());
    }
    if (meter_value.sampledValue.empty()) {
        return std::nullopt;
    }
    return meter_value;
}

ocpp::v2::ChargingStateEnum resumed_charging_state(const std::optional<ocpp::v2::ChargingStateEnum>& previous_state,
                                                   const bool paused_by_evse) {
    const auto state = previous_state.value_or(ocpp::v2::ChargingStateEnum::EVConnected);
    if (state == ocpp::v2::ChargingStateEnum::Idle) {
        return ocpp::v2::ChargingStateEnum::EVConnected;
    }
    if (paused_by_evse and
        (state == ocpp::v2::ChargingStateEnum::Charging or state == ocpp::v2::ChargingStateEnum::SuspendedEV)) {
        return ocpp::v2::ChargingStateEnum::SuspendedEVSE;
    }
    if (not paused_by_evse and state == ocpp::v2::ChargingStateEnum::SuspendedEVSE) {
        return ocpp::v2::ChargingStateEnum::Charging;
    }
    return state;
}

} // namespace ocpp_multi::resume_policy
