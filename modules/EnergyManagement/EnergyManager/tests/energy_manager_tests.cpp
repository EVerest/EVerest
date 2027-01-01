// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "JsonDefinedEnergyManagerTest.hpp"

static const std::string source1 = "SOURCE1";
static const std::string source2 = "SOURCE2";

namespace module {

// Register all json tests in the JSON_TESTS_LOCATION directory
void register_json_tests() {
    const std::filesystem::path json_tests{std::string(JSON_TESTS_LOCATION)};

    for (auto const& test_file : std::filesystem::directory_iterator{json_tests}) {
        if (test_file.is_regular_file()) {
            ::testing::RegisterTest("JsonDefinedEnergyManagerTest", test_file.path().stem().string().c_str(), nullptr,
                                    nullptr, __FILE__, __LINE__, [=]() -> JsonDefinedEnergyManagerTest* {
                                        return new JsonDefinedEnergyManagerTest(test_file.path());
                                    });
        }
    }
}

} // namespace module

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);

    // Add the JSON tests programmatically
    module::register_json_tests();

    return RUN_ALL_TESTS();
}

namespace module {

// One EVSE (2_0_one_external_limit.json, whose config has the defaults of manifest.yaml) and one update of a newly
// made energy manager
class SliceConfigTest : public JsonDefinedEnergyManagerTest {
protected:
    struct Update {
        nlohmann::json limits; // what the EVSE gets
        std::string log;       // everything logged since the energy manager was made
    };

    void SetUp() override {
        load_test(std::string(JSON_TESTS_LOCATION) + "/2_0_one_external_limit.json");
    }

    // the same current limit at every level of the tree
    void limit_current(double ampere) {
        nlohmann::json r = request;
        for (auto* node : {&r, &r["children"][0], &r["children"][0]["children"][0]}) {
            auto& entry = (*node)["schedule_import"][0];
            entry["limits_to_leaves"]["ac_max_current_A"]["value"] = ampere;
            entry["limits_to_root"]["ac_max_current_A"]["value"] = ampere;
        }
        request = r;
    }

    // the same watt limit at every level of the tree, and no current limit
    void limit_power_only(double watt) {
        nlohmann::json r = request;
        for (auto* node : {&r, &r["children"][0], &r["children"][0]["children"][0]}) {
            auto& entry = (*node)["schedule_import"][0];
            entry["limits_to_leaves"] = nlohmann::json::object();
            entry["limits_to_root"] = {{"total_power_W", {{"value", watt}, {"source", "SliceConfigTest"}}}};
        }
        request = r;
    }

    Update update_with(double slice_ampere, double slice_watt) {
        auto changed = config;
        changed.slice_ampere = slice_ampere;
        changed.slice_watt = slice_watt;

        testing::internal::CaptureStderr();
        testing::internal::CaptureStdout();
        EnergyManagerImpl manager(changed, [](const std::vector<types::energy::EnforcedLimits>&) {});
        const auto limits = manager.run_optimizer(request, start_times.front());
        const auto log = testing::internal::GetCapturedStderr() + testing::internal::GetCapturedStdout();

        return {nlohmann::json(limits.at(0)).at("limits_root_side"), log};
    }

    static bool fallback_logged(const Update& update, const std::string& setting) {
        return update.log.find(setting + " has to be greater than 0") != std::string::npos;
    }
};

TEST_F(SliceConfigTest, SliceAmpereOfZeroOrLessFallsBackToDefault) {
    limit_current(63.);
    const auto with_default = update_with(config.slice_ampere, config.slice_watt);

    // 1e-50 is 0 as the float the trading uses
    for (const double slice_ampere : {0., -config.slice_ampere, 1e-50}) {
        const auto update = update_with(slice_ampere, config.slice_watt);
        EXPECT_EQ(update.limits, with_default.limits) << "slice_ampere " << slice_ampere;
        EXPECT_TRUE(fallback_logged(update, "slice_ampere")) << "slice_ampere " << slice_ampere;
        EXPECT_FALSE(fallback_logged(update, "slice_watt")) << "slice_ampere " << slice_ampere;
    }
}

TEST_F(SliceConfigTest, SliceWattOfZeroOrLessFallsBackToDefault) {
    limit_power_only(100000.);
    const auto with_default = update_with(config.slice_ampere, config.slice_watt);

    for (const double slice_watt : {0., -config.slice_watt, 1e-50}) {
        const auto update = update_with(config.slice_ampere, slice_watt);
        EXPECT_EQ(update.limits, with_default.limits) << "slice_watt " << slice_watt;
        EXPECT_TRUE(fallback_logged(update, "slice_watt")) << "slice_watt " << slice_watt;
        EXPECT_FALSE(fallback_logged(update, "slice_ampere")) << "slice_watt " << slice_watt;
    }
}

TEST_F(SliceConfigTest, BothSlicesFallBackTogether) {
    for (const bool power_only : {false, true}) {
        if (power_only) {
            limit_power_only(100000.);
        } else {
            limit_current(63.);
        }
        const auto with_default = update_with(config.slice_ampere, config.slice_watt);
        const auto update = update_with(0., -config.slice_watt);
        EXPECT_EQ(update.limits, with_default.limits) << "power_only " << power_only;
        EXPECT_TRUE(fallback_logged(update, "slice_ampere")) << "power_only " << power_only;
        EXPECT_TRUE(fallback_logged(update, "slice_watt")) << "power_only " << power_only;
    }
}

// The watt slice is only used where an EVSE has a watt limit and no current limit
TEST_F(SliceConfigTest, UnusedSliceWattOfZeroOrLessChangesNoLimit) {
    limit_current(32.);
    const auto with_default = update_with(config.slice_ampere, config.slice_watt);
    EXPECT_EQ(with_default.limits.at("ac_max_current_A").at("value"), 32.);

    for (const double slice_watt : {0., -config.slice_watt}) {
        const auto update = update_with(config.slice_ampere, slice_watt);
        EXPECT_EQ(update.limits, with_default.limits) << "slice_watt " << slice_watt;
    }
}

TEST_F(SliceConfigTest, ValidSlicesAreUsedAsConfigured) {
    for (const bool power_only : {false, true}) {
        // far more than one update can give
        if (power_only) {
            limit_power_only(1e9);
        } else {
            limit_current(1e6);
        }
        const auto with_default = update_with(config.slice_ampere, config.slice_watt);
        const auto with_twice = update_with(2. * config.slice_ampere, 2. * config.slice_watt);
        const auto with_half = update_with(0.5 * config.slice_ampere, 0.5 * config.slice_watt);

        // a larger slice gets further in the same number of rounds
        const auto limit = power_only ? "total_power_W" : "ac_max_current_A";
        EXPECT_GT(with_twice.limits.at(limit).at("value"), with_default.limits.at(limit).at("value"));
        EXPECT_LT(with_half.limits.at(limit).at("value"), with_default.limits.at(limit).at("value"));

        for (const auto& update : {with_default, with_twice, with_half}) {
            EXPECT_FALSE(fallback_logged(update, "slice_ampere")) << "power_only " << power_only;
            EXPECT_FALSE(fallback_logged(update, "slice_watt")) << "power_only " << power_only;
        }
    }
}

} // namespace module

TEST(FreeFunctionTests, GetWattFreqTable) {
    std::vector<types::energy::FrequencyWattPoint> table{{49., -7000}, {50., 0}, {51., 7000}};

    EXPECT_EQ(module::get_watt_from_freq_table(table, 48.), -7000.);
    EXPECT_EQ(module::get_watt_from_freq_table(table, 49.), -7000.);
    EXPECT_EQ(module::get_watt_from_freq_table(table, 49.5), -3500.);
    EXPECT_EQ(module::get_watt_from_freq_table(table, 50.), 0.);
    EXPECT_EQ(module::get_watt_from_freq_table(table, 50.5), 3500.);
    EXPECT_EQ(module::get_watt_from_freq_table(table, 51.), 7000.);
    EXPECT_EQ(module::get_watt_from_freq_table(table, 52.), 7000.);
}

TEST(FreeFunctionTests, ApplyLimitIfSmaller) {
    std::optional<types::energy::NumberWithSource> base;
    types::energy::NumberWithSource result;
    const std::string source = "SOURCE";

    // Base has no value yet
    module::apply_limit_if_smaller(base, 20., source);
    EXPECT_TRUE(base.has_value());
    EXPECT_EQ(base.value().value, 20.);
    EXPECT_EQ(base.value().source, source);

    // Now base has a value, test if a bigger limit does not apply
    module::apply_limit_if_smaller(base, 21., source);
    EXPECT_TRUE(base.has_value());
    EXPECT_EQ(base.value().value, 20.);
    EXPECT_EQ(base.value().source, source);

    // Now base has a value, test if a smaller limit does apply
    module::apply_limit_if_smaller(base, 19., source);
    EXPECT_TRUE(base.has_value());
    EXPECT_EQ(base.value().value, 19.);
    EXPECT_EQ(base.value().source, source);
}

TEST(FreeFunctionTests, ApplySetpoints) {
    module::ScheduleReq imp;
    module::ScheduleReq::value_type v;

    // At first it is mostly empty
    v.timestamp = "2024-12-17T13:08:46.479Z";
    imp.push_back(v);
    // Add another entry with an ampere limit
    v.timestamp = "2024-12-17T13:08:47.479Z";
    v.limits_to_root.ac_max_current_A = {13.0, source1};
    imp.push_back(v);
    // Add another entry with an additional watt limit
    v.timestamp = "2024-12-17T13:08:48.479Z";
    v.limits_to_root.total_power_W = {2200.0, source2};
    imp.push_back(v);

    module::ScheduleReq exp{imp};

    module::ScheduleReq imp_orig{imp};
    module::ScheduleReq exp_orig{imp};

    module::ScheduleSetpoints setpoints;
    module::ScheduleSetpoints::value_type s;
    // At first no setpoint is actually set
    s.timestamp = "2024-12-17T13:08:46.479Z";
    setpoints.push_back(s);
    s.timestamp = "2024-12-17T13:08:47.479Z";
    setpoints.push_back(s);
    s.timestamp = "2024-12-17T13:08:48.479Z";
    setpoints.push_back(s);

    module::apply_setpoints(imp, exp, setpoints, {});

    EXPECT_FALSE(imp[0].limits_to_root.ac_max_current_A.has_value());
    EXPECT_FALSE(imp[0].limits_to_root.total_power_W.has_value());

    EXPECT_TRUE(imp[1].limits_to_root.ac_max_current_A.has_value());
    EXPECT_FALSE(imp[1].limits_to_root.total_power_W.has_value());
    EXPECT_EQ(imp[1].limits_to_root.ac_max_current_A.value().value, 13.0);
    EXPECT_EQ(imp[1].limits_to_root.ac_max_current_A.value().source, source1);

    EXPECT_TRUE(imp[2].limits_to_root.ac_max_current_A.has_value());
    EXPECT_TRUE(imp[2].limits_to_root.total_power_W.has_value());
    EXPECT_EQ(imp[2].limits_to_root.ac_max_current_A.value().value, 13.0);
    EXPECT_EQ(imp[2].limits_to_root.ac_max_current_A.value().source, source1);
    EXPECT_EQ(imp[2].limits_to_root.total_power_W.value().value, 2200.);
    EXPECT_EQ(imp[2].limits_to_root.total_power_W.value().source, source2);

    setpoints.clear();
    types::energy::SetpointType sp;
    sp.ac_current_A = 8.0;
    sp.source = "SOURCESETPOINT";
    s.setpoint = sp;
    s.timestamp = "2024-12-17T13:08:46.479Z";
    setpoints.push_back(s);
    s.timestamp = "2024-12-17T13:08:47.479Z";
    setpoints.push_back(s);
    s.timestamp = "2024-12-17T13:08:48.479Z";
    setpoints.push_back(s);

    module::apply_setpoints(imp, exp, setpoints, {});

    EXPECT_TRUE(imp[0].limits_to_root.ac_max_current_A.has_value());
    EXPECT_EQ(imp[0].limits_to_root.ac_max_current_A.value().value, 8.0);
    EXPECT_EQ(imp[0].limits_to_root.ac_max_current_A.value().source, "SOURCESETPOINT");
    EXPECT_FALSE(imp[0].limits_to_root.total_power_W.has_value());

    EXPECT_TRUE(imp[1].limits_to_root.ac_max_current_A.has_value());
    EXPECT_EQ(imp[1].limits_to_root.ac_max_current_A.value().value, 8.0);
    EXPECT_EQ(imp[1].limits_to_root.ac_max_current_A.value().source, "SOURCESETPOINT");
    EXPECT_FALSE(imp[1].limits_to_root.total_power_W.has_value());

    EXPECT_TRUE(imp[2].limits_to_root.ac_max_current_A.has_value());
    EXPECT_EQ(imp[2].limits_to_root.ac_max_current_A.value().value, 8.0);
    EXPECT_EQ(imp[2].limits_to_root.ac_max_current_A.value().source, "SOURCESETPOINT");
    EXPECT_TRUE(imp[2].limits_to_root.total_power_W.has_value());
    EXPECT_EQ(imp[2].limits_to_root.total_power_W.value().value, 2200);
    EXPECT_EQ(imp[2].limits_to_root.total_power_W.value().source, source2);

    EXPECT_TRUE(exp[0].limits_to_root.ac_max_current_A.has_value());
    EXPECT_EQ(exp[0].limits_to_root.ac_max_current_A.value().value, 0.0);
    EXPECT_EQ(exp[0].limits_to_root.ac_max_current_A.value().source, "SOURCESETPOINT");
    EXPECT_FALSE(exp[0].limits_to_root.total_power_W.has_value());

    EXPECT_TRUE(exp[1].limits_to_root.ac_max_current_A.has_value());
    EXPECT_EQ(exp[1].limits_to_root.ac_max_current_A.value().value, 0.0);
    EXPECT_EQ(exp[1].limits_to_root.ac_max_current_A.value().source, "SOURCESETPOINT");
    EXPECT_FALSE(exp[1].limits_to_root.total_power_W.has_value());

    EXPECT_TRUE(exp[2].limits_to_root.ac_max_current_A.has_value());
    EXPECT_EQ(exp[2].limits_to_root.ac_max_current_A.value().value, 0.0);
    EXPECT_EQ(exp[2].limits_to_root.ac_max_current_A.value().source, "SOURCESETPOINT");
    EXPECT_TRUE(exp[2].limits_to_root.total_power_W.has_value());
    EXPECT_EQ(exp[2].limits_to_root.total_power_W.value().value, 2200);
    EXPECT_EQ(exp[2].limits_to_root.total_power_W.value().source, source2);

    imp = imp_orig;
    exp = exp_orig;
    setpoints.clear();
    sp.ac_current_A = 14.0;
    sp.source = "SOURCESETPOINT";
    s.setpoint = sp;
    s.timestamp = "2024-12-17T13:08:46.479Z";
    setpoints.push_back(s);
    s.timestamp = "2024-12-17T13:08:47.479Z";
    setpoints.push_back(s);
    s.timestamp = "2024-12-17T13:08:48.479Z";
    setpoints.push_back(s);

    module::apply_setpoints(imp, exp, setpoints, {});

    EXPECT_TRUE(imp[0].limits_to_root.ac_max_current_A.has_value());
    EXPECT_EQ(imp[0].limits_to_root.ac_max_current_A.value().value, 14.0);
    EXPECT_EQ(imp[0].limits_to_root.ac_max_current_A.value().source, "SOURCESETPOINT");
    EXPECT_FALSE(imp[0].limits_to_root.total_power_W.has_value());

    EXPECT_TRUE(imp[1].limits_to_root.ac_max_current_A.has_value());
    EXPECT_EQ(imp[1].limits_to_root.ac_max_current_A.value().value, 13.0);
    EXPECT_EQ(imp[1].limits_to_root.ac_max_current_A.value().source, source1);
    EXPECT_FALSE(imp[1].limits_to_root.total_power_W.has_value());

    EXPECT_TRUE(imp[2].limits_to_root.ac_max_current_A.has_value());
    EXPECT_EQ(imp[2].limits_to_root.ac_max_current_A.value().value, 13.0);
    EXPECT_EQ(imp[2].limits_to_root.ac_max_current_A.value().source, source1);
    EXPECT_TRUE(imp[2].limits_to_root.total_power_W.has_value());
    EXPECT_EQ(imp[2].limits_to_root.total_power_W.value().value, 2200);
    EXPECT_EQ(imp[2].limits_to_root.total_power_W.value().source, source2);

    EXPECT_TRUE(exp[0].limits_to_root.ac_max_current_A.has_value());
    EXPECT_EQ(exp[0].limits_to_root.ac_max_current_A.value().value, 0.0);
    EXPECT_EQ(exp[0].limits_to_root.ac_max_current_A.value().source, "SOURCESETPOINT");
    EXPECT_FALSE(exp[0].limits_to_root.total_power_W.has_value());

    EXPECT_TRUE(exp[1].limits_to_root.ac_max_current_A.has_value());
    EXPECT_EQ(exp[1].limits_to_root.ac_max_current_A.value().value, 0.0);
    EXPECT_EQ(exp[1].limits_to_root.ac_max_current_A.value().source, "SOURCESETPOINT");
    EXPECT_FALSE(exp[1].limits_to_root.total_power_W.has_value());

    EXPECT_TRUE(exp[2].limits_to_root.ac_max_current_A.has_value());
    EXPECT_EQ(exp[2].limits_to_root.ac_max_current_A.value().value, 0.0);
    EXPECT_EQ(exp[2].limits_to_root.ac_max_current_A.value().source, "SOURCESETPOINT");
    EXPECT_TRUE(exp[2].limits_to_root.total_power_W.has_value());
    EXPECT_EQ(exp[2].limits_to_root.total_power_W.value().value, 2200);
    EXPECT_EQ(exp[2].limits_to_root.total_power_W.value().source, source2);
}
