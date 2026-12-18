// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace iso15118::ev::params {

struct DcEvseLimits {
    float current{std::numeric_limits<float>::infinity()};
    float power{std::numeric_limits<float>::infinity()};

    void update(float amps, std::optional<float> watts) {
        if (std::isfinite(amps))
            current = std::max(0.0F, amps);
        if (watts)
            power = std::max(0.0F, *watts);
    }

    float limit_current(float amps, float volts) const {
        const float limit = std::min(amps, current);
        return volts > 0 ? std::min(limit, power / volts) : limit;
    }
};

struct DcChargeParams {
    float max_charge_power{0.0f};
    float max_charge_current{0.0f};
    // Discharge limits are magnitudes; discharge_on_wire gives them their sign.
    float max_discharge_power{0.0f};
    float min_discharge_power{0.0f};
    float max_discharge_current{0.0f};
    float max_voltage{0.0f};
    float min_voltage{0.0f};
    float energy_capacity{0.0f};
    float target_voltage{0.0f};
    float target_current{0.0f};

    double present_soc{0.0};
    // Whether present_soc has been reported; ISO 15118-20 sends DisplayParameters only then.
    bool present_soc_known{false};
    float present_voltage{0.0f};
    bool connector_lock_fault{false};
    std::optional<float> transfer_charge_current;
    std::optional<float> transfer_discharge_current;

    DcChargeParams for_charge_loop(const DcEvseLimits& evse) const {
        auto result = *this;
        result.max_charge_current = std::min(max_charge_current, transfer_charge_current.value_or(max_charge_current));
        result.target_current = evse.limit_current(std::min(target_current, result.max_charge_current), target_voltage);
        if (transfer_discharge_current) {
            result.max_discharge_current = std::min(max_discharge_current, *transfer_discharge_current);
            if (result.max_discharge_current == 0) {
                result.max_discharge_power = 0;
                result.min_discharge_power = 0;
            }
        }
        return result;
    }
};

} // namespace iso15118::ev::params
