// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <charge_bridge/mcs_bsp.hpp>
#include <cmath>
#include <cstdint>
#include <protocol/cb_config.h>
#include <string>
#include <vector>

// Operator texts for the error flags of the safety firmware that stand for more than one cause, and
// the host's own check of the configuration it sends.
//
// The module reports every fault that keeps the relays off as one bit, and several bits are shared
// between causes because a flag of its own needs a step of the protocol version (safety manual,
// chapter 17.5 of the ChargeBridge safety document). A text that names one cause sends the operator
// to the wrong part, so each text here names every cause its flag can have. They live in a header,
// not in the tables of evse_bsp_api.cpp and ev_bsp_api.cpp, so that both tables use the same words
// and the tests can read them.
namespace charge_bridge::safety_text {

// --- sub types of the EVerest errors (VendorError) ---------------------------------------------
constexpr auto config_subtype = "CONFIGMEM";
constexpr auto cp_selftest_subtype = "CPSELFTEST";
constexpr auto pp_selftest_subtype = "PPSELFTEST";
constexpr auto clock_fault_subtype = "CLOCK";
constexpr auto relay_output_subtype = "RELAYOUTPUT";
constexpr auto temp_input_open_subtype = "TEMPSENSOROPEN";

// --- flags with several causes -----------------------------------------------------------------

// cp_selftest_failed. Two diagnostics of the CP front end share it, both judged while unplugged
// (CP state A); a fault found there keeps the relays off for the next session.
constexpr auto cp_selftest_failed =
    "ChargeBridge CP circuit fault, found while unplugged (CP state A). Causes: "
    "(1) CP self-test failed: the CP line did not read the expected level with the test load switched on; "
    "(2) the CP read-back disagrees with the +12 V supply rail. "
    "Relays stay off until the test passes or the readings agree again";

constexpr auto pp_selftest_failed = "ChargeBridge PP circuit self-test failed";

// clock_fault. The second cause latches, the first does not, and the flag cannot say which it is.
constexpr auto clock_fault =
    "ChargeBridge clock or ADC fault. Causes: "
    "(1) the main clock does not match the internal oscillator; "
    "(2) the ADC data were not refreshed (latched after 3 cycles until the ChargeBridge is reset). "
    "Relays stay off";

// relay_output_fault. Both causes latch until reset.
constexpr auto relay_output_fault =
    "ChargeBridge output fault, latched until the ChargeBridge is reset. Causes: "
    "(1) a relay control output read high while the relay was commanded off; "
    "(2) the emergency output does not follow its command (another device drives the line, or it is shorted). "
    "Relays stay off; keep the charging output de-energised";

constexpr auto temp_input_open = "Plug temperature sensor not connected";

// config_mem_error: every cause but a rejected configuration. The rejected configuration is put in
// front of this by config_fault_message(), because it is the one cause the operator can remove.
constexpr auto config_fault_other_causes =
    "Other causes of this flag: "
    "(2) no configuration received since the reset of the ChargeBridge while a vehicle is connected; "
    "(3) overvoltage monitoring requested while ADC input 0 is not in mode OVM; "
    "(4) the two copies of the configuration in the ChargeBridge differ (memory fault); "
    "(5) the board variant differs from its stored copy; "
    "(6) wrong interrupt priority setting in the ChargeBridge; "
    "(7) wrong program sequence (the ChargeBridge resets within about 10 ms); "
    "(8) start-up fault of the ChargeBridge: a lock of its security configuration did not read back "
    "(relays stay off until the ChargeBridge is reset; if it persists, replace the module)";

// What the module checks before it accepts a configuration (safety document, 5.6). The module does
// not say which value it rejected, so this list is what the operator has to go through when the
// host's own check below finds nothing.
constexpr auto config_checks =
    "The ChargeBridge checks: safety.pp_mode disabled, Type 1 or Type 2; safety.cp_avg_ms 10 to 50; "
    "per relay: relay_mode PowerRelay or GPIO, feedback_delay_ms 10 to 1000 (PowerRelay with feedback enabled), "
    "pwm_dc 0 to 100, switchoff_delay_ms 0 to 100; safety.temperature_limit_C 0 (off) or 1 to 90; "
    "io.adc_N: mode Generic, OverTemperature or OVM, OVM on adc_0 only, OverTemperature on adc_1 and adc_2 only, "
    "calibration coefficients finite; "
    "a newer firmware also rejects mode OVM on a CB-CCS-EV or CB-CAN module";

// --- overvoltage latches -----------------------------------------------------------------------

constexpr auto overvoltage_emergency =
    "DC output overvoltage, fast limit: emergency shutdown by the ChargeBridge. Latched in the ChargeBridge until the "
    "vehicle is unplugged (CP state A) or the ChargeBridge is reset; the host cannot reset it";
constexpr auto overvoltage_error =
    "DC output voltage above the session maximum, slow limit: shutdown by the ChargeBridge. Latched in the "
    "ChargeBridge until the vehicle is unplugged (CP state A) or the ChargeBridge is reset; the host cannot reset it";

// --- the host's own check of the configuration ---------------------------------------------------

// The ranges of section 5.6, as the Secure firmware checks them (Secure/cb-ccs/config_check.h of the
// firmware). The module is the authority and says only "rejected"; this copy exists to name the
// value. One entry per value out of range, with the key of the YAML file; empty if the host finds
// nothing.
inline std::vector<std::string> find_rejected_config_values(CbConfig const& config) {
    std::vector<std::string> found;
    auto const& safety = config.safety;
    auto const not_switch = [](std::uint8_t value) { return value > 1; };

    if (static_cast<std::uint8_t>(safety.pp_mode) > static_cast<std::uint8_t>(CBSM_EU)) {
        found.push_back("safety.pp_mode is not disabled, Type 1 or Type 2");
    }
    if (safety.cp_avg_ms < 10 or safety.cp_avg_ms > 50) {
        found.push_back("safety.cp_avg_ms is " + std::to_string(safety.cp_avg_ms) + ", permitted 10 to 50");
    }
    for (std::size_t i = 0; i < 3; ++i) {
        auto const relay = safety.relays[i]; // copied out of the packed structure
        auto const key = "safety.relay_" + std::to_string(i + 1) + ".";
        auto const is_power_relay = static_cast<std::uint8_t>(relay.relay_mode) == static_cast<std::uint8_t>(0);
        if (static_cast<std::uint8_t>(relay.relay_mode) > 1) {
            found.push_back(key + "relay_mode is not PowerRelay or GPIO");
        }
        if (not_switch(relay.feedback_enabled)) {
            found.push_back(key + "feedback_enabled is not 0 or 1");
        }
        if (is_power_relay and relay.feedback_enabled not_eq 0 and
            (relay.feedback_delay_ms < 10 or relay.feedback_delay_ms > 1000)) {
            found.push_back(key + "feedback_delay_ms is " + std::to_string(relay.feedback_delay_ms) +
                            ", permitted 10 to 1000 for a PowerRelay with feedback enabled");
        }
        if (not_switch(relay.feedback_inverted)) {
            found.push_back(key + "feedback_inverted is not 0 or 1");
        }
        if (relay.pwm_dc > 100) {
            found.push_back(key + "pwm_dc is " + std::to_string(relay.pwm_dc) + ", permitted 0 to 100");
        }
        if (relay.switchoff_delay_ms > 100) {
            found.push_back(key + "switchoff_delay_ms is " + std::to_string(relay.switchoff_delay_ms) +
                            ", permitted 0 to 100");
        }
    }
    if (not_switch(safety.inverted_emergency_input)) {
        found.push_back("safety.inverted_emergency_input is not 0 or 1");
    }
    if (safety.temperature_limit_C > 90) {
        found.push_back("safety.temperature_limit_C is " + std::to_string(safety.temperature_limit_C) +
                        ", permitted 0 (off) or 1 to 90");
    }
    if (not_switch(safety.enable_stop_charging_input)) {
        found.push_back("safety.enable_stop_charging_input is not 0 or 1");
    }
    if (not_switch(safety.emergency_input_non_latching)) {
        found.push_back("safety.emergency_input_non_latching is not 0 or 1");
    }
    for (std::size_t i = 0; i < CB_NUMBER_OF_ADCS; ++i) {
        auto const adc = config.adcs[i]; // copied out of the packed structure
        auto const key = "io.adc_" + std::to_string(i) + ".";
        auto const mode = static_cast<std::uint8_t>(adc.mode);
        if (mode not_eq CBA_Generic and mode not_eq CBA_OverTemp and mode not_eq CBA_OVM) {
            found.push_back(key + "mode is not Generic, OverTemperature or OVM");
        }
        if (mode == CBA_OVM and i not_eq 0) {
            found.push_back(key + "mode is OVM, permitted on adc_0 only");
        }
        if (mode == CBA_OverTemp and i not_eq 1 and i not_eq 2) {
            found.push_back(key + "mode is OverTemperature, permitted on adc_1 and adc_2 only");
        }
        for (std::size_t k = 0; k < CB_ADC_CALIB_NCOEFF; ++k) {
            float const coeff = adc.calib_coeff[k];
            if (not std::isfinite(coeff)) {
                found.push_back(key + "calib_c" + std::to_string(k) + " is not a finite number");
            }
        }
    }
    return found;
}

// One line for the console at start-up, when the host already knows that the module will refuse.
// Empty if there is nothing to say.
inline std::string config_rejection_notice(std::vector<std::string> const& rejected_values) {
    if (rejected_values.empty()) {
        return {};
    }
    std::string notice = "Configuration rejected by the module (the relays stay off until a valid one is sent): ";
    for (std::size_t i = 0; i < rejected_values.size(); ++i) {
        notice += (i == 0 ? "" : "; ") + rejected_values[i];
    }
    return notice;
}

// The text for config_mem_error. It always starts with the rejected configuration: with the values
// the host's own check found, or - if it found none - with the list of what the module checks. The
// other causes follow, because the flag alone cannot tell them apart.
inline std::string config_fault_message(std::vector<std::string> const& rejected_values) {
    std::string message;
    if (rejected_values.empty()) {
        message = "Configuration rejected by the module, or internal fault of the ChargeBridge; relays stay off. "
                  "Cause (1): configuration rejected by the module, a value is outside its permitted range. "
                  "The module does not say which one, and the check of the host found none. ";
        message += config_checks;
    } else {
        message = config_rejection_notice(rejected_values);
    }
    message += ". ";
    message += config_fault_other_causes;
    return message;
}

} // namespace charge_bridge::safety_text
