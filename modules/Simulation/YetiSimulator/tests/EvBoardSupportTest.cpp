// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "board_support/evse_board_supportImpl.hpp"
#include "ev_board_support/ev_board_supportImpl.hpp"
#include "rcd/ac_rcdImpl.hpp"
#include <ModuleAdapterStub.hpp>
#include <gtest/gtest.h>
#include <memory>

namespace {

using types::ev_board_support::EvCpState;
namespace ev_bsp = module::ev_board_support;

class EvBoardSupport : public module::ev_board_support::ev_board_supportImpl {
public:
    using ev_board_supportImpl::ev_board_supportImpl;
    using ev_board_supportImpl::handle_allow_power_on;
    using ev_board_supportImpl::handle_enable;
    using ev_board_supportImpl::handle_set_ac_max_current;
    using ev_board_supportImpl::handle_set_cp_state;
};

struct Adapter : module::stub::QuietModuleAdapterStub {
    std::vector<types::board_support_common::Event> events;

    void publish_fn(const std::string&, const std::string& name, Value value) override {
        if (name == "bsp_event") {
            events.push_back(value.get<types::board_support_common::BspEvent>().event);
        }
    }
};

class EvBoardSupportTest : public testing::Test {
protected:
    Adapter adapter;
    Everest::MqttProvider mqtt{adapter};
    Everest::TelemetryProvider telemetry{adapter};
    module::Conf config{};
    Everest::PtrContainer<module::YetiSimulator> simulator_ptr;
    module::ev_board_support::Conf ev_config;
    module::board_support::Conf evse_config;
    module::rcd::Conf rcd_config;
    module::YetiSimulator simulator{
        ModuleInfo{},
        mqtt,
        telemetry,
        nullptr,
        nullptr,
        std::make_unique<module::board_support::evse_board_supportImpl>(&adapter, simulator_ptr, evse_config),
        std::make_unique<EvBoardSupport>(&adapter, simulator_ptr, ev_config),
        std::make_unique<module::rcd::ac_rcdImpl>(&adapter, simulator_ptr, rcd_config),
        nullptr,
        config};
    EvBoardSupport& ev_bsp = static_cast<EvBoardSupport&>(*simulator.p_ev_board_support);

    void SetUp() override {
        simulator_ptr.set(&simulator);
        simulator.reset_module_state();
    }

    void set_cp_state(EvCpState state) {
        ev_bsp.handle_set_cp_state(state);
    }
};

TEST_F(EvBoardSupportTest, UnplugDuringForcedFIsRemembered) {
    set_cp_state(EvCpState::B);
    adapter.events.clear();
    simulator.module_state->pwm_error_f = true;

    set_cp_state(EvCpState::A);

    // The EVSE must continue driving F, while the physical unplug is retained for
    // the simulation to observe after the EVSE releases F.
    EXPECT_TRUE(simulator.module_state->pwm_error_f);
    EXPECT_TRUE(adapter.events.empty());
    EXPECT_DOUBLE_EQ(simulator.module_state->simdata_setting.cp_voltage, ev_bsp::CP_VOLTAGE_A);
}

TEST_F(EvBoardSupportTest, LatestEvStateDuringForcedFIsRemembered) {
    set_cp_state(EvCpState::B);
    adapter.events.clear();
    simulator.module_state->pwm_error_f = true;

    set_cp_state(EvCpState::C);
    EXPECT_TRUE(simulator.module_state->pwm_error_f);
    EXPECT_TRUE(adapter.events.empty());
    EXPECT_DOUBLE_EQ(simulator.module_state->simdata_setting.cp_voltage, ev_bsp::CP_VOLTAGE_C);

    set_cp_state(EvCpState::B);
    EXPECT_TRUE(simulator.module_state->pwm_error_f);
    EXPECT_TRUE(adapter.events.empty());
    EXPECT_DOUBLE_EQ(simulator.module_state->simdata_setting.cp_voltage, ev_bsp::CP_VOLTAGE_B);
}

TEST_F(EvBoardSupportTest, WithdrawnPermissionReportsAnOpenContactorOnlyWhenOpen) {
    bool allow = false;
    using Event = types::board_support_common::Event;
    using State = module::state::State;
    simulator.module_state->current_state = State::STATE_C;
    ev_bsp.handle_allow_power_on(allow);
    simulator.publish_ev_contactor_feedback();
    EXPECT_TRUE(adapter.events.empty());

    simulator.module_state->relais_on = true;
    simulator.publish_ev_contactor_feedback();
    EXPECT_EQ(adapter.events, std::vector{Event::PowerOn});
    simulator.module_state->relais_on = false;
    simulator.publish_ev_contactor_feedback();
    EXPECT_EQ(adapter.events, (std::vector{Event::PowerOn, Event::PowerOff}));

    simulator.module_state->relais_on = true;
    simulator.publish_ev_contactor_feedback();
    EXPECT_EQ(adapter.events.back(), Event::PowerOn);
    simulator.module_state->current_state = State::STATE_B;
    simulator.module_state->relais_on = false;
    simulator.publish_ev_contactor_feedback();
    adapter.events.clear();
    ev_bsp.handle_allow_power_on(allow);
    simulator.publish_ev_contactor_feedback();
    simulator.publish_ev_contactor_feedback();
    EXPECT_EQ(adapter.events, std::vector{Event::PowerOff});
}

TEST_F(EvBoardSupportTest, ParkedBoardConfirmsTheOpenContactorAfterDisable) {
    using Event = types::board_support_common::Event;
    bool disable = false;
    simulator.module_state->simulation_enabled = true;
    simulator.module_state->relais_on = true;
    simulator.publish_ev_contactor_feedback();
    ev_bsp.handle_allow_power_on(disable);
    ev_bsp.handle_enable(disable);
    simulator.simulation_step();
    EXPECT_FALSE(simulator.module_state->relais_on);
    EXPECT_EQ(adapter.events, (std::vector{Event::PowerOn, Event::A, Event::PowerOff}));
}

TEST_F(EvBoardSupportTest, AcMaxCurrentHoldsUntilUnplug) {
    bool enable = true;
    ev_bsp.handle_enable(enable);
    simulator.module_state->power_on_allowed = true;
    const auto draw_in_c = [this] {
        simulator.pwm_on(0.5);
        set_cp_state(EvCpState::C);
        for (int step = 0; step < 3; ++step) {
            simulator.simulation_step();
        }
        return simulator.module_state->simdata_setting.currents.L1;
    };
    const auto unplug = [this] {
        set_cp_state(EvCpState::A);
        for (int step = 0; step < 2; ++step) {
            simulator.simulation_step();
        }
        set_cp_state(EvCpState::B);
        simulator.simulation_step();
    };

    double zero = 0;
    ev_bsp.handle_set_ac_max_current(zero);
    EXPECT_DOUBLE_EQ(draw_in_c(), 0.0);
    unplug();
    EXPECT_DOUBLE_EQ(draw_in_c(), 30.0);
}

TEST_F(EvBoardSupportTest, RestoringEvStateClearsErrorE) {
    for (const auto state : {EvCpState::A, EvCpState::B, EvCpState::C, EvCpState::D}) {
        set_cp_state(EvCpState::E);
        ASSERT_TRUE(simulator.module_state->simdata_setting.error_e);
        set_cp_state(state);
        EXPECT_FALSE(simulator.module_state->simdata_setting.error_e);
    }
}

} // namespace
