// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "JsonDefinedEnergyManagerTest.hpp"
#include "EnergyManagerConfigJson.hpp"
#include "everest/logging.hpp"

#include <chrono>
#include <fstream>
#include <thread>

namespace module {

JsonDefinedEnergyManagerTest::JsonDefinedEnergyManagerTest() = default;

JsonDefinedEnergyManagerTest::JsonDefinedEnergyManagerTest(const std::filesystem::path& path) {
    load_test(path);
}

void JsonDefinedEnergyManagerTest::TestBody() {
    run_test(start_times);
}

void JsonDefinedEnergyManagerTest::load_test(const std::filesystem::path& path) {
    std::ifstream f(path.c_str());
    json data;
    try {
        data = json::parse(f);
    } catch (...) {
        EVLOG_error << "Cannot parse JSON file " << path;
    }

    if (data.contains("basefile")) {
        // Load base file first
        std::filesystem::path basefile = std::filesystem::path(path).parent_path() / std::string(data.at("basefile"));
        std::ifstream bf(basefile.c_str());
        json databf = json::parse(bf);

        // Apply patches
        data = databf.patch(data.at("patches"));
    }
    this->request = data.at("request");

    for (auto results : data.at("expected_results")) {
        std::vector<types::energy::EnforcedLimits> l;
        for (auto limit : results) {
            types::energy::EnforcedLimits e;
            from_json(limit, e);
            l.push_back(e);
        }
        this->expected_results.push_back(l);
    }

    // Recreate the EnergyManagerImpl with the config from the test
    this->config = data.at("config");
    this->impl.reset(
        new EnergyManagerImpl(this->config, [](const std::vector<types::energy::EnforcedLimits>& limits) { return; }));

    this->comment = path;
    for (auto start_time : data.at("start_times")) {
        this->start_times.push_back(Everest::Date::from_rfc3339(start_time));
    }
}

void JsonDefinedEnergyManagerTest::run_test(std::vector<date::utc_clock::time_point> _start_times) {

    assert(_start_times.size() == expected_results.size());

    for (int i = 0; i < _start_times.size(); i++) {

        const auto enforced_limits = this->impl->run_optimizer(request, _start_times[i]);

        json diff = json::diff(json(expected_results[i]), json(enforced_limits));
        ASSERT_EQ(diff.size(), 0) << "At start time " << _start_times[i] << ": Diff to expected output:" << std::endl
                                  << diff.dump(2) << std::endl
                                  << "----------------------------------------" << std::endl
                                  << "Comment: " << std::endl
                                  << comment << std::endl
                                  << "----------------------------------------" << std::endl
                                  << "Full Request: " << std::endl
                                  << request << "----------------------------------------" << std::endl
                                  << "Full Enforced Limits: " << std::endl
                                  << json(enforced_limits).dump(4) << "----------------------------------------"
                                  << std::endl;
    }
}

// Example to modify the test after loading
// TEST_F(JsonDefinedEnergyManagerTest, json_based_test_01) {
//     load_test(std::string(JSON_TESTS_LOCATION) + "/1_0_two_evse_load_balancing.json");

//     // Do here any modifications to the test
//     this->request;
//     this->expected_result;

//     run_test();
// }

namespace {

// The number of phases the optimizer allows the first EVSE of the result
int allowed_phases(const std::vector<types::energy::EnforcedLimits>& limits) {
    return limits.at(0).limits_root_side.ac_max_phase_count.value().value;
}

} // namespace

// The wait before going back to three phases (switch_3ph1ph_time_hysteresis_s) is a duration. The time of day
// handed to run_optimizer must not stretch or cut it.
class PhaseSwitchWaitTest : public JsonDefinedEnergyManagerTest {
protected:
    // 11 kW are available the whole time, so three phases are wanted from the first run on
    void load_three_phases_wanted(int time_hysteresis_s) {
        load_test(std::string(JSON_TESTS_LOCATION) + "/5_ac_phase_switching.json");
        request.children.at(0).schedule_import.resize(1);
        config.switch_3ph1ph_time_hysteresis_s = time_hysteresis_s;
        impl.reset(
            new EnergyManagerImpl(config, [](const std::vector<types::energy::EnforcedLimits>& limits) { return; }));
    }
};

TEST_F(PhaseSwitchWaitTest, ThreePhasesAfterTheWait) {
    load_three_phases_wanted(1);
    EXPECT_EQ(allowed_phases(impl->run_optimizer(request, date::utc_clock::now())), 1);

    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    EXPECT_EQ(allowed_phases(impl->run_optimizer(request, date::utc_clock::now())), 3);
}

TEST_F(PhaseSwitchWaitTest, SystemTimeSetBackDoesNotStretchTheWait) {
    load_three_phases_wanted(1);
    EXPECT_EQ(allowed_phases(impl->run_optimizer(request, date::utc_clock::now())), 1);

    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    // the wait is over, and the system time was set back one hour in between
    EXPECT_EQ(allowed_phases(impl->run_optimizer(request, date::utc_clock::now() - std::chrono::hours(1))), 3);
}

TEST_F(PhaseSwitchWaitTest, SystemTimeSetForwardDoesNotCutTheWait) {
    load_three_phases_wanted(30);
    EXPECT_EQ(allowed_phases(impl->run_optimizer(request, date::utc_clock::now())), 1);

    // no time has passed, and the system time was set forward one hour in between
    EXPECT_EQ(allowed_phases(impl->run_optimizer(request, date::utc_clock::now() + std::chrono::hours(1))), 1);
}

TEST_F(PhaseSwitchWaitTest, WaitStartsWhenOnePhaseWasLastWanted) {
    load_three_phases_wanted(30);
    auto& evse = request.children.at(0).children.at(0);
    auto& available_power = request.children.at(0).schedule_import.at(0).limits_to_root.total_power_W;

    // no wait for the first decision after plugging in
    evse.evse_state = types::energy::EvseState::Unplugged;
    impl->run_optimizer(request, date::utc_clock::now());
    evse.evse_state = types::energy::EvseState::Charging;
    EXPECT_EQ(allowed_phases(impl->run_optimizer(request, date::utc_clock::now())), 3);

    // 2 kW are too little for three phases
    available_power.value().value = 2000.0;
    EXPECT_EQ(allowed_phases(impl->run_optimizer(request, date::utc_clock::now())), 1);

    // 11 kW are back, and the wait has only just begun
    available_power.value().value = 11000.0;
    EXPECT_EQ(allowed_phases(impl->run_optimizer(request, date::utc_clock::now())), 1);
}

} // namespace module
