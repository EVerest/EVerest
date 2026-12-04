// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gtest/gtest.h>

#include <optional>

#include <generated/types/evse_board_support.hpp>
#include <generated/types/iso15118.hpp>

#include "ac_target_values.hpp"

using ServiceCategory = types::iso15118::ServiceCategory;

namespace {

types::evse_board_support::HardwareCapabilities make_caps(int max_phase_count_import, int max_phase_count_export) {
    types::evse_board_support::HardwareCapabilities caps{};
    caps.max_phase_count_import = max_phase_count_import;
    caps.max_phase_count_export = max_phase_count_export;
    return caps;
}

} // namespace

TEST(AcTargetValuesTest, ac_services_have_an_ac_target) {
    for (const auto service :
         {ServiceCategory::AC, ServiceCategory::AC_BPT, ServiceCategory::AC_DER_IEC, ServiceCategory::AC_DER_SAE}) {
        EXPECT_TRUE(module::ac_target_values_for(service, 16.0f, 230.0, make_caps(3, 1)).has_value());
    }
}

TEST(AcTargetValuesTest, zero_current_is_a_zero_target) {
    const auto target = module::ac_target_values_for(ServiceCategory::AC_DER_SAE, 0.0f, 230.0, make_caps(3, 1));

    ASSERT_TRUE(target.has_value());
    EXPECT_FLOAT_EQ(target->target_active_power.total, 0.0f);
}

TEST(AcTargetValuesTest, sae_import_scales_by_import_phases) {
    const auto target = module::ac_target_values_for(ServiceCategory::AC_DER_SAE, 16.0f, 230.0, make_caps(3, 1));

    ASSERT_TRUE(target.has_value());
    EXPECT_FLOAT_EQ(target->target_active_power.total, 11040.0f);
}

TEST(AcTargetValuesTest, export_scales_by_export_phases) {
    const auto target = module::ac_target_values_for(ServiceCategory::AC_BPT, -10.0f, 230.0, make_caps(3, 1));

    ASSERT_TRUE(target.has_value());
    EXPECT_FLOAT_EQ(target->target_active_power.total, -2300.0f);
}

TEST(AcTargetValuesTest, dc_services_have_no_ac_target) {
    for (const auto service : {ServiceCategory::DC, ServiceCategory::DC_BPT, ServiceCategory::MCS}) {
        EXPECT_FALSE(module::ac_target_values_for(service, 16.0f, 230.0, make_caps(3, 1)).has_value());
    }
}

TEST(AcTargetValuesTest, no_service_has_no_ac_target) {
    EXPECT_FALSE(module::ac_target_values_for(std::nullopt, 16.0f, 230.0, make_caps(3, 1)).has_value());
}
