// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "ac_target_values.hpp"

namespace module {

std::optional<types::iso15118::AcTargetValues>
ac_target_values_for(std::optional<types::iso15118::ServiceCategory> service, float ampere, double nominal_voltage,
                     const types::evse_board_support::HardwareCapabilities& caps) {
    using types::iso15118::ServiceCategory;
    if (service != ServiceCategory::AC and service != ServiceCategory::AC_BPT and
        service != ServiceCategory::AC_DER_IEC and service != ServiceCategory::AC_DER_SAE) {
        return std::nullopt;
    }

    const auto phase_count = ampere < 0.0f ? caps.max_phase_count_export : caps.max_phase_count_import;
    types::iso15118::AcTargetValues target{};
    target.target_active_power.total = ampere * static_cast<float>(nominal_voltage) * phase_count;
    return target;
}

} // namespace module
