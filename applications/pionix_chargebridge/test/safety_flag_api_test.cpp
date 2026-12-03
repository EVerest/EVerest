// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

// What the EVerest API adapters publish for the error flags of the safety firmware, run against a
// recorded MQTT sink: a status packet of the module goes in, the raise_error and clear_error
// messages come out. Covers the path of a rejected configuration (flag config_mem_error) from the
// configuration of the bridge to the text EVerest gets, and the overvoltage latches, which the host
// cannot reset.

#include <charge_bridge/everest_api/ev_bsp_api.hpp>
#include <charge_bridge/everest_api/evse_bsp_api.hpp>
#include <charge_bridge/everest_api/ovm_api.hpp>
#include <charge_bridge/safety_flag_text.hpp>

#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {

using charge_bridge::safety_error_mask;
using charge_bridge::to_bit;
namespace text = charge_bridge::safety_text;

using Messages = std::vector<std::pair<std::string, std::string>>;

bool contains(std::string const& where, std::string const& what) {
    return where.find(what) != std::string::npos;
}

// The payloads published on `topic` that contain `part`.
std::vector<std::string> published(Messages const& messages, std::string const& topic, std::string const& part) {
    std::vector<std::string> result;
    for (auto const& [t, payload] : messages) {
        if (t == topic and contains(payload, part)) {
            result.push_back(payload);
        }
    }
    return result;
}

evse_bsp_cb_to_host status_with(std::uint32_t flags, CpState cp = CpState_B) {
    evse_bsp_cb_to_host msg;
    std::memset(&msg, 0, sizeof(msg));
    msg.cp_state = cp;
    msg.error_flags.raw = flags;
    return msg;
}

struct EvseRig {
    explicit EvseRig(std::vector<std::string> rejected = {}) : api(make_config(std::move(rejected)), "cb", host) {
        api.set_mqtt_tx([this](auto const& topic, auto const& payload) { messages.emplace_back(topic, payload); });
    }
    static charge_bridge::evse_bsp::evse_bsp_config make_config(std::vector<std::string> rejected) {
        charge_bridge::evse_bsp::evse_bsp_config config;
        config.rejected_config_values = std::move(rejected);
        return config;
    }
    evse_bsp_host_to_cb host{};
    Messages messages;
    charge_bridge::evse_bsp::evse_bsp_api api;
};

struct OvmRig {
    OvmRig() : api({}, "cb", host) {
        api.set_mqtt_tx([this](auto const& topic, auto const& payload) { messages.emplace_back(topic, payload); });
        api.set_cb_tx([this](auto const& msg) { sent.push_back(msg); });
    }
    evse_bsp_host_to_cb host{};
    Messages messages;
    std::vector<evse_bsp_host_to_cb> sent;
    charge_bridge::evse_bsp::ovm_api api;
};

std::uint32_t ov_emergency() {
    SafetyErrorFlags f{};
    f.flags.dc_hv_ov_emergency = 1;
    return f.raw;
}

std::uint32_t ov_error() {
    SafetyErrorFlags f{};
    f.flags.dc_hv_ov_error = 1;
    return f.raw;
}

TEST(evse_flags, a_rejected_configuration_is_raised_as_such_with_the_value_the_host_found) {
    EvseRig rig({"safety.cp_avg_ms is 5, permitted 10 to 50"});
    rig.api.set_cb_message(status_with(to_bit(safety_error_mask::config_mem_error)));

    auto const raised = published(rig.messages, "raise_error", text::config_subtype);
    ASSERT_EQ(raised.size(), 1u);
    EXPECT_TRUE(contains(raised.front(), "VendorError"));
    EXPECT_TRUE(contains(raised.front(), "Configuration rejected by the module"));
    EXPECT_TRUE(contains(raised.front(), "safety.cp_avg_ms is 5, permitted 10 to 50"));
    // The flag has other causes, and the text still names them.
    EXPECT_TRUE(contains(raised.front(), "start-up fault"));
}

TEST(evse_flags, without_a_finding_of_the_host_the_error_lists_what_the_module_checks) {
    EvseRig rig;
    rig.api.set_cb_message(status_with(to_bit(safety_error_mask::config_mem_error)));

    auto const raised = published(rig.messages, "raise_error", text::config_subtype);
    ASSERT_EQ(raised.size(), 1u);
    EXPECT_TRUE(contains(raised.front(), "Configuration rejected by the module"));
    EXPECT_TRUE(contains(raised.front(), "cp_avg_ms 10 to 50"));
    EXPECT_TRUE(contains(raised.front(), "OverTemperature on adc_1 and adc_2 only"));
}

TEST(evse_flags, the_configuration_error_is_cleared_when_the_module_accepts_a_configuration) {
    EvseRig rig;
    rig.api.set_cb_message(status_with(to_bit(safety_error_mask::config_mem_error)));
    rig.messages.clear();
    rig.api.set_cb_message(status_with(0));
    EXPECT_EQ(published(rig.messages, "clear_error", text::config_subtype).size(), 1u);
    EXPECT_TRUE(published(rig.messages, "raise_error", "").empty());
}

TEST(evse_flags, each_flag_with_several_causes_is_raised_with_all_of_them) {
    struct Case {
        safety_error_mask mask;
        const char* subtype;
        const char* message;
    };
    for (auto const& c : {
             Case{safety_error_mask::cp_selftest_failed, text::cp_selftest_subtype, text::cp_selftest_failed},
             Case{safety_error_mask::clock_fault, text::clock_fault_subtype, text::clock_fault},
             Case{safety_error_mask::relay_output_fault, text::relay_output_subtype, text::relay_output_fault},
             Case{safety_error_mask::pp_selftest_failed, text::pp_selftest_subtype, text::pp_selftest_failed},
             Case{safety_error_mask::temp_input_open, text::temp_input_open_subtype, text::temp_input_open},
         }) {
        EvseRig rig;
        rig.api.set_cb_message(status_with(to_bit(c.mask)));
        auto const raised = published(rig.messages, "raise_error", c.subtype);
        ASSERT_EQ(raised.size(), 1u) << c.subtype;
        EXPECT_TRUE(contains(raised.front(), "VendorError")) << c.subtype;
        EXPECT_TRUE(contains(raised.front(), c.message)) << c.subtype;
    }
}

// Every flag of the wire header that says why the relays are off, against what reaches EVerest. The
// three flags left out are states and not faults (CP not in state C, PWM not enabled, no permission
// of EVerest); they are shown on the console only.
TEST(evse_flags, every_fault_flag_of_the_module_is_raised_towards_everest) {
    std::uint32_t const not_faults = to_bit(safety_error_mask::cp_not_state_c) |
                                     to_bit(safety_error_mask::pwm_not_enabled) |
                                     to_bit(safety_error_mask::external_allow_power_on);
    SafetyErrorFlags named{};
    named.raw = 0xFFFFFFFFu;
    named.flags.reserved = 0;
    int checked = 0;
    for (std::uint32_t bit = 1; bit != 0; bit <<= 1) {
        if ((named.raw & bit) == 0 or (not_faults & bit) != 0) {
            continue;
        }
        ++checked;
        EvseRig evse;
        evse.api.set_cb_message(status_with(bit));
        OvmRig ovm;
        ovm.api.set_cb_message(status_with(bit));
        auto const on_bsp = published(evse.messages, "raise_error", "").size();
        auto const on_ovm = published(ovm.messages, "raise_error", "").size();
        if (bit == ov_error()) {
            // The slow overvoltage limit belongs to the OVM interface alone.
            EXPECT_EQ(on_bsp, 0u);
            EXPECT_EQ(on_ovm, 1u);
        } else if (bit == ov_emergency()) {
            EXPECT_EQ(on_bsp, 1u);
            EXPECT_EQ(on_ovm, 1u);
        } else {
            EXPECT_EQ(on_bsp, 1u) << "bit " << bit;
            EXPECT_EQ(on_ovm, 0u) << "bit " << bit;
        }
        // And each is cleared again when the module drops it.
        evse.messages.clear();
        evse.api.set_cb_message(status_with(0));
        EXPECT_EQ(published(evse.messages, "clear_error", "").size(), on_bsp) << "bit " << bit;
    }
    // 24 named bits, 3 of them states.
    EXPECT_EQ(checked, 21);
}

// The module withdraws the permission by itself in CP state A, but the tool repeats what it
// holds with every packet: the stored permission has to end with the unplug.
TEST(evse_permission, the_stored_permission_ends_when_the_module_reports_cp_state_a) {
    EvseRig rig;
    rig.api.set_cb_message(status_with(0, CpState_C));
    rig.api.dispatch("allow_power_on", R"({"allow_power_on":true,"reason":"FullPowerCharging"})");
    ASSERT_EQ(rig.host.allow_power_on, 1);
    rig.api.set_cb_message(status_with(0, CpState_B));
    EXPECT_EQ(rig.host.allow_power_on, 1) << "state B keeps the permission of the session";
    rig.api.set_cb_message(status_with(0, CpState_A));
    EXPECT_EQ(rig.host.allow_power_on, 0);
    rig.api.set_cb_message(status_with(0, CpState_B));
    rig.api.set_cb_message(status_with(0, CpState_C));
    EXPECT_EQ(rig.host.allow_power_on, 0) << "the next session needs a new permission";
    rig.api.dispatch("allow_power_on", R"({"allow_power_on":true,"reason":"FullPowerCharging"})");
    EXPECT_EQ(rig.host.allow_power_on, 1);
}

TEST(ev_flags, a_rejected_configuration_reaches_everest_on_the_ev_side_too) {
    evse_bsp_host_to_cb host{};
    Messages messages;
    charge_bridge::evse_bsp::evse_ev_bsp_config config;
    config.rejected_config_values = {"io.adc_3.mode is OVM, permitted on adc_0 only"};
    charge_bridge::evse_bsp::ev_bsp_api api(config, "cb", host);
    api.set_mqtt_tx([&](auto const& topic, auto const& payload) { messages.emplace_back(topic, payload); });

    api.set_cb_message(status_with(to_bit(safety_error_mask::config_mem_error)));
    auto const raised = published(messages, "raise_error", text::config_subtype);
    ASSERT_EQ(raised.size(), 1u);
    EXPECT_TRUE(contains(raised.front(), "VendorError"));
    EXPECT_TRUE(contains(raised.front(), "Configuration rejected by the module"));
    EXPECT_TRUE(contains(raised.front(), "io.adc_3.mode is OVM"));

    messages.clear();
    api.set_cb_message(status_with(0));
    EXPECT_EQ(published(messages, "clear_error", text::config_subtype).size(), 1u);
}

TEST(ovm_flags, the_reset_command_never_asks_the_module_to_clear_a_latch) {
    OvmRig rig;
    rig.api.dispatch("start", "");
    rig.api.set_cb_message(status_with(ov_emergency(), CpState_C));
    rig.messages.clear();

    rig.api.dispatch("reset_over_voltage_error", "");
    EXPECT_EQ(rig.host.ovm_reset_errors, 0);
    for (auto const& msg : rig.sent) {
        EXPECT_EQ(msg.ovm_reset_errors, 0);
    }
    // And the error stays: the module still reports the latch.
    EXPECT_TRUE(published(rig.messages, "clear_error", "").empty());
}

TEST(ovm_flags, an_overvoltage_error_says_how_it_clears_and_clears_when_the_module_drops_the_flag) {
    OvmRig rig;
    rig.api.set_cb_message(status_with(ov_emergency() | ov_error(), CpState_C));
    auto const raised = published(rig.messages, "raise_error", "MREC5OverVoltage");
    ASSERT_EQ(raised.size(), 2u);
    for (auto const& payload : raised) {
        EXPECT_TRUE(contains(payload, "unplugged (CP state A)")) << payload;
        EXPECT_TRUE(contains(payload, "the host cannot reset it")) << payload;
    }
    EXPECT_EQ(published(rig.messages, "raise_error", "Emergency").size(), 1u);
    EXPECT_EQ(published(rig.messages, "raise_error", "\"Error\"").size(), 1u);

    // The vehicle is unplugged: the module clears its latches in CP state A, and only then are the
    // errors cleared towards EVerest.
    rig.messages.clear();
    rig.api.set_cb_message(status_with(0, CpState_A));
    EXPECT_EQ(published(rig.messages, "clear_error", "Emergency").size(), 1u);
    EXPECT_EQ(published(rig.messages, "clear_error", "\"Error\"").size(), 1u);
}

} // namespace
