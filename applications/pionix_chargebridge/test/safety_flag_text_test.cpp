// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

// The texts of the error flags that stand for more than one cause, and the host's own check of the
// configuration it sends to the module.
//
// The module reports a rejected configuration, a start-up fault and six other conditions with one
// flag, and two faults each with three more (ChargeBridge safety document, 17.5). A text that names
// one cause sends the operator to the wrong part. These tests pin every cause to its text, so that
// a cause cannot be dropped in an edit; the ranges of the configuration check are those of section
// 5.6 of that document.

#include <charge_bridge/safety_flag_text.hpp>

#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <limits>
#include <set>
#include <string>
#include <vector>

namespace {

namespace text = charge_bridge::safety_text;

bool contains(std::string const& where, std::string const& what) {
    return where.find(what) != std::string::npos;
}

// A configuration every value of which is inside its range.
CbConfig valid_config() {
    CbConfig config;
    std::memset(&config, 0, sizeof(config));
    config.safety.pp_mode = CBSM_EU;
    config.safety.cp_avg_ms = 10;
    for (auto& relay : config.safety.relays) {
        relay.relay_mode = static_cast<decltype(relay.relay_mode)>(0);
        relay.feedback_enabled = 1;
        relay.feedback_delay_ms = 200;
        relay.pwm_dc = 100;
    }
    config.safety.temperature_limit_C = 80;
    config.safety.enable_stop_charging_input = 1;
    config.adcs[0].mode = CBA_OVM;
    config.adcs[1].mode = CBA_OverTemp;
    config.adcs[2].mode = CBA_OverTemp;
    config.adcs[3].mode = CBA_Generic;
    for (auto& adc : config.adcs) {
        adc.calib_coeff[1] = 1.0f;
    }
    return config;
}

std::vector<std::string> rejected(CbConfig const& config) {
    return text::find_rejected_config_values(config);
}

// Exactly one finding, and it names the key.
void expect_one(CbConfig const& config, std::string const& key) {
    auto const found = rejected(config);
    ASSERT_EQ(found.size(), 1u) << key;
    EXPECT_TRUE(contains(found.front(), key)) << found.front();
}

TEST(safety_flag_text, cp_selftest_names_both_causes) {
    std::string const t = text::cp_selftest_failed;
    EXPECT_TRUE(contains(t, "self-test failed"));
    EXPECT_TRUE(contains(t, "disagrees with the +12 V supply rail"));
    EXPECT_TRUE(contains(t, "CP state A"));
}

TEST(safety_flag_text, clock_fault_names_both_causes) {
    std::string const t = text::clock_fault;
    EXPECT_TRUE(contains(t, "main clock does not match the internal oscillator"));
    EXPECT_TRUE(contains(t, "ADC data were not refreshed"));
    EXPECT_TRUE(contains(t, "until the ChargeBridge is reset"));
}

TEST(safety_flag_text, relay_output_fault_names_both_causes) {
    std::string const t = text::relay_output_fault;
    EXPECT_TRUE(contains(t, "relay control output read high while the relay was commanded off"));
    EXPECT_TRUE(contains(t, "emergency output does not follow its command"));
    EXPECT_TRUE(contains(t, "latched until the ChargeBridge is reset"));
}

TEST(safety_flag_text, overvoltage_texts_say_how_the_latch_clears) {
    for (std::string const t : {text::overvoltage_emergency, text::overvoltage_error}) {
        EXPECT_TRUE(contains(t, "unplugged (CP state A)")) << t;
        EXPECT_TRUE(contains(t, "the host cannot reset it")) << t;
    }
    EXPECT_NE(std::string(text::overvoltage_emergency), std::string(text::overvoltage_error));
}

TEST(safety_flag_text, config_fault_names_every_cause) {
    auto const t = text::config_fault_message({});
    // The cause the operator can remove comes first and under the name the manual uses.
    EXPECT_EQ(t.find("Configuration rejected by the module"), 0u);
    EXPECT_TRUE(contains(t, "no configuration received since the reset"));
    EXPECT_TRUE(contains(t, "overvoltage monitoring requested while ADC input 0 is not in mode OVM"));
    EXPECT_TRUE(contains(t, "two copies of the configuration"));
    EXPECT_TRUE(contains(t, "board variant differs from its stored copy"));
    EXPECT_TRUE(contains(t, "interrupt priority"));
    EXPECT_TRUE(contains(t, "program sequence"));
    EXPECT_TRUE(contains(t, "start-up fault"));
    EXPECT_TRUE(contains(t, "until the ChargeBridge is reset"));
}

TEST(safety_flag_text, config_fault_without_a_finding_lists_what_the_module_checks) {
    auto const t = text::config_fault_message({});
    for (auto const* check :
         {"pp_mode", "cp_avg_ms 10 to 50", "relay_mode", "feedback_delay_ms 10 to 1000", "pwm_dc 0 to 100",
          "switchoff_delay_ms 0 to 100", "temperature_limit_C 0 (off) or 1 to 90", "OVM on adc_0 only",
          "OverTemperature on adc_1 and adc_2 only", "coefficients finite", "CB-CCS-EV or CB-CAN"}) {
        EXPECT_TRUE(contains(t, check)) << check;
    }
}

TEST(safety_flag_text, config_fault_with_a_finding_names_the_value_and_still_the_other_causes) {
    auto config = valid_config();
    config.safety.cp_avg_ms = 5;
    auto const t = text::config_fault_message(rejected(config));
    EXPECT_EQ(t.find("Configuration rejected by the module"), 0u);
    EXPECT_TRUE(contains(t, "safety.cp_avg_ms is 5, permitted 10 to 50"));
    EXPECT_TRUE(contains(t, "start-up fault"));
    EXPECT_TRUE(contains(t, "two copies of the configuration"));
}

TEST(safety_flag_text, the_texts_are_distinct) {
    std::set<std::string> const texts = {
        text::cp_selftest_failed,       text::pp_selftest_failed,    text::clock_fault,
        text::relay_output_fault,       text::temp_input_open,       text::overvoltage_error,
        text::config_fault_message({}), text::overvoltage_emergency,
    };
    EXPECT_EQ(texts.size(), 8u);
    std::set<std::string> const subtypes = {
        text::config_subtype,      text::cp_selftest_subtype,  text::pp_selftest_subtype,
        text::clock_fault_subtype, text::relay_output_subtype, text::temp_input_open_subtype,
    };
    EXPECT_EQ(subtypes.size(), 6u);
}

TEST(config_check, a_valid_configuration_has_no_finding) {
    EXPECT_TRUE(rejected(valid_config()).empty());
    EXPECT_TRUE(text::config_rejection_notice({}).empty());
}

TEST(config_check, the_limits_themselves_are_inside_the_range) {
    auto config = valid_config();
    config.safety.cp_avg_ms = 50;
    config.safety.temperature_limit_C = 90;
    config.safety.relays[0].feedback_delay_ms = 10;
    config.safety.relays[1].feedback_delay_ms = 1000;
    config.safety.relays[2].switchoff_delay_ms = 100;
    config.safety.temperature_limit_C = 90;
    EXPECT_TRUE(rejected(config).empty());
    config.safety.temperature_limit_C = 0; // off
    EXPECT_TRUE(rejected(config).empty());
}

TEST(config_check, each_value_out_of_range_is_named) {
    {
        auto c = valid_config();
        c.safety.pp_mode = static_cast<CbSafetyMode>(3);
        expect_one(c, "safety.pp_mode");
    }
    for (std::uint8_t value : {std::uint8_t{9}, std::uint8_t{51}}) {
        auto c = valid_config();
        c.safety.cp_avg_ms = value;
        expect_one(c, "safety.cp_avg_ms");
    }
    {
        auto c = valid_config();
        c.safety.temperature_limit_C = 91;
        expect_one(c, "safety.temperature_limit_C");
    }
    {
        auto c = valid_config();
        c.safety.inverted_emergency_input = 2;
        expect_one(c, "safety.inverted_emergency_input");
    }
    {
        auto c = valid_config();
        c.safety.enable_stop_charging_input = 2;
        expect_one(c, "safety.enable_stop_charging_input");
    }
    {
        auto c = valid_config();
        c.safety.emergency_input_non_latching = 2;
        expect_one(c, "safety.emergency_input_non_latching");
    }
}

TEST(config_check, each_relay_value_out_of_range_is_named_with_its_relay) {
    {
        auto c = valid_config();
        c.safety.relays[1].relay_mode = static_cast<decltype(c.safety.relays[1].relay_mode)>(2);
        expect_one(c, "safety.relay_2.relay_mode");
    }
    for (std::uint16_t value : {std::uint16_t{9}, std::uint16_t{1001}}) {
        auto c = valid_config();
        c.safety.relays[0].feedback_delay_ms = value;
        expect_one(c, "safety.relay_1.feedback_delay_ms");
    }
    {
        auto c = valid_config();
        c.safety.relays[2].pwm_dc = 101;
        expect_one(c, "safety.relay_3.pwm_dc");
    }
    {
        auto c = valid_config();
        c.safety.relays[2].switchoff_delay_ms = 101;
        expect_one(c, "safety.relay_3.switchoff_delay_ms");
    }
    {
        auto c = valid_config();
        c.safety.relays[0].feedback_enabled = 2;
        // feedback_enabled itself; the delay is in range
        expect_one(c, "safety.relay_1.feedback_enabled");
    }
    {
        auto c = valid_config();
        c.safety.relays[0].feedback_inverted = 2;
        expect_one(c, "safety.relay_1.feedback_inverted");
    }
}

TEST(config_check, the_feedback_delay_is_checked_only_where_the_module_uses_it) {
    // The module checks the delay for a power relay with feedback enabled; a host leaves it at 0
    // for an output without feedback or in general-purpose mode.
    auto c = valid_config();
    c.safety.relays[0].feedback_enabled = 0;
    c.safety.relays[0].feedback_delay_ms = 0;
    c.safety.relays[1].relay_mode = static_cast<decltype(c.safety.relays[1].relay_mode)>(1);
    c.safety.relays[1].feedback_delay_ms = 0;
    EXPECT_TRUE(rejected(c).empty());
}

TEST(config_check, adc_modes_are_bound_to_their_inputs) {
    {
        auto c = valid_config();
        c.adcs[3].mode = CBA_OVM;
        expect_one(c, "io.adc_3.mode is OVM");
    }
    for (std::size_t channel : {std::size_t{0}, std::size_t{3}}) {
        auto c = valid_config();
        c.adcs[channel].mode = CBA_OverTemp;
        expect_one(c, "io.adc_" + std::to_string(channel) + ".mode is OverTemperature");
    }
    {
        auto c = valid_config();
        c.adcs[1].mode = static_cast<CbAdcMode>(2); // there is no mode 2
        expect_one(c, "io.adc_1.mode is not");
    }
    {
        // Generic is permitted everywhere, also on the temperature inputs.
        auto c = valid_config();
        for (auto& adc : c.adcs) {
            adc.mode = CBA_Generic;
        }
        EXPECT_TRUE(rejected(c).empty());
    }
}

TEST(config_check, a_coefficient_that_is_not_finite_is_named) {
    for (float bad : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                      -std::numeric_limits<float>::infinity()}) {
        auto c = valid_config();
        c.adcs[2].calib_coeff[3] = bad;
        expect_one(c, "io.adc_2.calib_c3");
    }
}

TEST(config_check, the_notice_names_the_rejection_and_every_value) {
    auto c = valid_config();
    c.safety.cp_avg_ms = 5;
    c.adcs[3].mode = CBA_OVM;
    auto const found = rejected(c);
    ASSERT_EQ(found.size(), 2u);
    auto const notice = text::config_rejection_notice(found);
    EXPECT_EQ(notice.find("Configuration rejected by the module"), 0u);
    EXPECT_TRUE(contains(notice, "safety.cp_avg_ms"));
    EXPECT_TRUE(contains(notice, "io.adc_3.mode"));
}

} // namespace
