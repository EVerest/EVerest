// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <optional>

#include <generated/types/evse_board_support.hpp>
#include <generated/types/iso15118.hpp>

namespace module {

/// \brief The ISO 15118-20 AC target values for a max current of \p ampere on the selected \p service.
///
/// Returns nullopt unless \p service is AC, AC_BPT, AC_DER_IEC or AC_DER_SAE. The sign of \p ampere carries the
/// direction (see Charger::set_max_current), so an export target scales by the export phase count.
std::optional<types::iso15118::AcTargetValues>
ac_target_values_for(std::optional<types::iso15118::ServiceCategory> service, float ampere, double nominal_voltage,
                     const types::evse_board_support::HardwareCapabilities& caps);

} // namespace module
