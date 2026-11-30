// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "../main/EvCtlRuntime.hpp"
#include "../main/FsmContext.hpp"
#include "../main/SocIntegrator.hpp"
#include "../main/states/Charging.hpp"
#include "../main/states/Plugged.hpp"
#include "../main/states/V2GNegotiating.hpp"
#include "TestFixture.hpp"
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <catch2/catch_test_macros.hpp>
#include <everest/util/fsm/fsm.hpp>

#include <generated/types/iso15118.hpp>

using namespace module;
using namespace module::test;
namespace api = everest::lib::API::V1_0::types::ev_controller;

namespace {
// The runtime's composition for one event: the pre-feed var pass, then the state.
void deliver(FsmContext& ctx, fsm::v2::FSM<StateBase>& fsm, const Event& ev) {
    EvCtlRuntime::apply_passthrough_vars(ctx, ev);
    fsm.feed(ev);
}
} // namespace

TEST_CASE("EvController AC EVSE limit clamping", "[evctl][aclimit]") {
    TestFixture fx;
    fx.profile["ac"]["nominal_voltage"] = 230.0;
    fx.profile["ac"]["phases"] = 3;

    SECTION("Charging: IsoAcMaxCurrent=0 clamps applied current to 0") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIso2);
        ctx->vars.charging_current_a = 16.0f;
        power_flowing(*ctx);
        ctx->vars.pwm_duty_cycle = 5;
        ctx->update_power_flow();
        Charging s{*ctx};
        fx.mocks.bsp.clear();

        Event ev{IsoAcMaxCurrentEvt{/*max_current_a=*/0.0f}};
        EvCtlRuntime::apply_passthrough_vars(*ctx, ev);
        auto result = s.feed(ev);

        CHECK(result.new_state == nullptr);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_ac_max_current(current=0)"));
        CHECK(ctx->vars.charging_current_a == 16.0f);
    }

    SECTION("Charging: separate phase targets apply the L1 target without dividing it again") {
        // Each phase requests 3450 W at 230 V, so the applied current is 15 A.
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIso2);
        ctx->vars.charging_current_a = 16.0f;
        power_flowing(*ctx);
        ctx->vars.pwm_duty_cycle = 5;
        ctx->update_power_flow();
        Charging s{*ctx};
        fx.mocks.bsp.clear();

        ::types::iso15118::AcTargetPower tp{};
        tp.target_active_power = 3450.0f;
        tp.target_active_power_L2 = 3450.0f;
        tp.target_active_power_L3 = 3450.0f;
        Event ev{IsoAcTargetPowerEvt{tp}};
        EvCtlRuntime::apply_passthrough_vars(*ctx, ev);
        auto result = s.feed(ev);

        CHECK(result.new_state == nullptr);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_ac_max_current(current=15)"));
        CHECK(ctx->vars.charging_current_a == 16.0f);
    }

    SECTION("Charging: an aggregate power target is shared by all three phases") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIso2);
        ctx->vars.charging_current_a = 16.0f;
        power_flowing(*ctx);
        ctx->vars.pwm_duty_cycle = 5;
        ctx->update_power_flow();
        Charging s{*ctx};
        fx.mocks.bsp.clear();

        ::types::iso15118::AcTargetPower tp{};
        tp.target_active_power = 3450.0f;
        const Event ev{IsoAcTargetPowerEvt{tp}};
        EvCtlRuntime::apply_passthrough_vars(*ctx, ev);
        s.feed(ev);

        CHECK(contains_substr(fx.mocks.bsp.records, "set_ac_max_current(current=5)"));
        CHECK(ctx->vars.charging_current_a == 16.0f);
    }

    SECTION("Charging: SetChargingCurrent re-clamps against the most recent EVSE limit") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        power_flowing(*ctx);
        ctx->vars.pwm_duty_cycle = 5;
        ctx->update_power_flow();
        Charging s{*ctx};
        fx.mocks.bsp.clear();
        ctx->vars.evse_ac_max_current_a = 10.0f;

        Event ev{EventKind::SetChargingCurrent};
        ev.payload = api::SetChargingCurrentParams{16.0f, true};
        auto result = s.feed(ev);

        CHECK(result.new_state == nullptr);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_ac_max_current(current=10)"));
        CHECK(ctx->vars.charging_current_a == 16.0f);
    }

    SECTION("Charging: SetChargingCurrent below the EVSE limit applies verbatim") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        ctx->vars.evse_ac_max_current_a = 10.0f;
        power_flowing(*ctx);
        ctx->vars.pwm_duty_cycle = 5;
        ctx->update_power_flow();
        Charging s{*ctx};
        fx.mocks.bsp.clear();

        Event ev{EventKind::SetChargingCurrent};
        ev.payload = api::SetChargingCurrentParams{6.0f, true};
        auto result = s.feed(ev);

        CHECK(result.new_state == nullptr);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_ac_max_current(current=6)"));
        CHECK(ctx->vars.charging_current_a == 6.0f);
    }

    SECTION("Plugged: BeginSession clamps the AC params against an earlier EVSE limit") {
        auto ctx = fx.make_ctx();
        ctx->pending_car = merge_patch(ctx->pending_car, car_patch("ISO15118_2", "AC"));
        ctx->vars.evse_ac_max_current_a = 8.0f;
        Plugged s{*ctx};
        fx.mocks.bsp.clear();

        auto result = s.feed(Event{BeginSessionEvt{}});
        set_mode(*ctx, api::ChargeMode::AcIso2);
        power_flowing(*ctx);
        ctx->vars.pwm_duty_cycle = 5;
        ctx->update_power_flow();

        CHECK_FALSE(result.new_state);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_ac_max_current(current=8)"));
        CHECK(ctx->vars.charging_current_a == 16.0f);
    }

    SECTION("Charging::enter clamps the first applied current to the EVSE limit") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        ctx->vars.charging_current_a = 16.0f;
        ctx->vars.three_phases = true;
        ctx->vars.evse_ac_max_current_a = 12.0f;
        power_flowing(*ctx);
        ctx->vars.pwm_duty_cycle = 5;
        Charging s{*ctx};
        fx.mocks.bsp.clear();

        s.enter();

        CHECK(contains_substr(fx.mocks.bsp.records, "set_ac_max_current(current=12)"));
        CHECK(ctx->vars.charging_current_a == 16.0f);
    }

    SECTION("Charging: raising IsoAcMaxCurrent restores applied current toward desired") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIso2);
        ctx->vars.charging_current_a = 16.0f;
        ctx->vars.three_phases = true;
        power_flowing(*ctx);
        ctx->vars.pwm_duty_cycle = 5;
        ctx->update_power_flow();
        Charging s{*ctx};
        fx.mocks.bsp.clear();

        const Event zero{IsoAcMaxCurrentEvt{/*max_current_a=*/0.0f}};
        EvCtlRuntime::apply_passthrough_vars(*ctx, zero);
        s.feed(zero);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_ac_max_current(current=0)"));
        CHECK(ctx->vars.charging_current_a == 16.0f);

        fx.mocks.bsp.clear();
        const Event raised{IsoAcMaxCurrentEvt{/*max_current_a=*/32.0f}};
        EvCtlRuntime::apply_passthrough_vars(*ctx, raised);
        s.feed(raised);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_ac_max_current(current=16)"));
        CHECK(ctx->vars.charging_current_a == 16.0f);
    }
}

TEST_CASE("EvController keeps the EVSE AC limit per session", "[evctl][aclimit][aclimit-session]") {
    TestFixture fx;

    SECTION("a limit from an ended session does not clamp the next one") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIso2);
        ctx->vars.charging_current_a = 16.0f;
        power_flowing(*ctx);
        ctx->vars.pwm_duty_cycle = 5;
        fsm::v2::FSM<StateBase> fsm{std::make_unique<Charging>(*ctx)};
        deliver(*ctx, fsm, Event{IsoAcMaxCurrentEvt{6.0f}});
        REQUIRE(contains_substr(fx.mocks.bsp.records, "set_ac_max_current(current=6)"));

        // The EV stops; the next session is IEC and has no ISO peer to lift the limit.
        finish_stopping(*ctx);
        ctx->pending_car = merge_patch(ctx->pending_car, api::CarProfilePatch{{{"protocols", {"IEC61851"}},
                                                                               {"services", {"AC"}},
                                                                               {"ac",
                                                                                {{"max_current_a", 32.0},
                                                                                 {"max_charge_power_w", 22080},
                                                                                 {"charging_current_a", 32.0},
                                                                                 {"phases", 3}}}}});
        Plugged plugged{*ctx};
        fx.mocks.bsp.clear();
        plugged.feed(Event{BeginSessionEvt{ctx->vars.plug_generation}});
        set_mode(*ctx, api::ChargeMode::AcIec);
        power_flowing(*ctx);
        ctx->update_power_flow();

        CHECK(contains_substr(fx.mocks.bsp.records, "set_ac_max_current(current=32)"));
    }

    SECTION("a limit received during negotiation clamps the first charging current") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIso2);
        ctx->vars.charging_current_a = 16.0f;
        fsm::v2::FSM<StateBase> fsm{std::make_unique<V2GNegotiating>(*ctx)};
        deliver(*ctx, fsm, Event{IsoAcMaxCurrentEvt{10.0f}});
        fx.mocks.bsp.clear();

        deliver(*ctx, fsm, Event{IsoNegotiationEvt{IsoMilestone::PowerReady}});
        deliver(*ctx, fsm, Event{IsoNegotiationEvt{IsoMilestone::PowerDeliveryStartSent}});
        power_flowing(*ctx);
        ctx->vars.pwm_duty_cycle = 5;
        ctx->update_power_flow();

        REQUIRE(fsm.get_current_state_id() == StateId::Charging);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_ac_max_current(current=10)"));
        CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "set_ac_max_current(current=16)"));
    }

    SECTION("a limit outside a session is not kept") {
        auto ctx = fx.make_ctx();
        EvCtlRuntime::apply_passthrough_vars(*ctx, Event{IsoAcMaxCurrentEvt{6.0f}});
        CHECK_FALSE(ctx->vars.evse_ac_max_current_a.has_value());
    }
}

TEST_CASE("AC board draw and energy respect the charge power rating", "[evctl][ac-power-cap]") {
    TestFixture fx;
    fx.profile["ac"]["max_charge_power_w"] = 6900;
    fx.cfg.tick_interval_ms = 1000;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::AcIso2);
    power_flowing(*ctx);
    ctx->vars.pwm_duty_cycle = 5;
    ctx->apply_battery_current();
    CHECK(contains_substr(fx.mocks.bsp.records, "set_ac_max_current(current=10)"));
    const auto initial = ctx->vars.battery_charge_wh;
    soc_step(*ctx);
    CHECK_THAT(ctx->vars.battery_charge_wh - initial, Catch::Matchers::WithinAbs(6900.0 / 3600, 0.001));
}

TEST_CASE("A single-phase ISO 15118-2 selection controls the board and meter", "[evctl][selected-phases]") {
    TestFixture fx;
    fx.cfg.tick_interval_ms = 1000;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::AcIso2);
    V2GNegotiating state{*ctx};
    state.feed(Event{IsoNegotiationEvt{*ctx->vars.selected(), 1}});
    power_flowing(*ctx);
    ctx->vars.pwm_duty_cycle = 5;
    ctx->set_desired_ac_params(16, true);
    CHECK(contains_substr(fx.mocks.bsp.records, "set_three_phases(three_phases=false)"));
    const auto initial = ctx->vars.battery_charge_wh;
    soc_step(*ctx);
    CHECK_THAT(ctx->vars.battery_charge_wh - initial, Catch::Matchers::WithinAbs(3680.0 / 3600, 0.001));
}
