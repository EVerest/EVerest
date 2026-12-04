// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "../main/states/BcbToggling.hpp"
#include "../main/FsmContext.hpp"
#include "../main/StateBase.hpp"
#include "../main/states/Charging.hpp"
#include "../main/states/Paused.hpp"
#include "../main/states/V2GNegotiating.hpp"
#include "TestFixture.hpp"

#include <catch2/catch_test_macros.hpp>
#include <everest/util/fsm/fsm.hpp>
#include <everest_api_types/ev_controller/codec.hpp>

#include <algorithm>
#include <chrono>
#include <memory>
#include <string>

using namespace module;
using namespace module::test;
namespace api = everest::lib::API::V1_0::types::ev_controller;

namespace {

int count_substr(const std::vector<std::string>& records, const std::string& needle) {
    return static_cast<int>(std::count_if(records.begin(), records.end(),
                                          [&](const std::string& r) { return r.find(needle) != std::string::npos; }));
}

} // namespace

TEST_CASE("EvController BcbToggling cycle B<->C * 3 rounds -> V2GNegotiating", "[evctl][group2]") {
    TestFixture fx;

    SECTION("enter sets CP=B, arms 250ms, publishes BcbToggling") {
        auto ctx = fx.make_ctx();
        ctx->vars.bcb_remaining = 6;
        BcbToggling s{*ctx};
        s.enter();
        CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=B)"));
        REQUIRE_FALSE(fx.timer.state_timer_arms.empty());
        CHECK(fx.timer.state_timer_arms.back() == std::chrono::milliseconds(250));
    }

    SECTION("enter defaults bcb_remaining to 6 when unset") {
        auto ctx = fx.make_ctx();
        ctx->vars.bcb_remaining = 0;
        BcbToggling s{*ctx};
        s.enter();
        CHECK(ctx->vars.bcb_remaining == 6);
    }

    SECTION("enter preserves pre-seeded bcb_remaining value") {
        auto ctx = fx.make_ctx();
        ctx->vars.bcb_remaining = 6;
        BcbToggling s{*ctx};
        s.enter();
        CHECK(ctx->vars.bcb_remaining == 6);
    }

    SECTION("6 StateDeadlines cycle B<->C and final one transitions to V2GNegotiating") {
        auto ctx = fx.make_ctx();
        ctx->vars.bcb_remaining = 6;
        BcbToggling s{*ctx};
        s.enter();
        fx.mocks.bsp.clear();

        for (int i = 0; i < 5; ++i) {
            auto result = s.feed(Event{EventKind::StateDeadline});
            CHECK_FALSE(result.new_state);
        }
        auto result = s.feed(Event{EventKind::StateDeadline});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::V2GNegotiating);

        CHECK(count_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=C)") == 3);
        CHECK(count_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=B)") == 3);
    }

    SECTION("After 5 StateDeadlines, bcb_remaining=1 and timer re-armed at 250ms") {
        auto ctx = fx.make_ctx();
        ctx->vars.bcb_remaining = 6;
        BcbToggling s{*ctx};
        for (int i = 0; i < 5; ++i) {
            s.feed(Event{EventKind::StateDeadline});
        }
        CHECK(ctx->vars.bcb_remaining == 1);
        CHECK(std::count(fx.timer.state_timer_arms.begin(), fx.timer.state_timer_arms.end(),
                         std::chrono::milliseconds(250)) >= 5);
    }

    SECTION("Paused.feed(ResumeSession) in ISO mode seeds bcb_remaining=6 and -> BcbToggling") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        Paused p{*ctx};
        auto result = p.feed(Event{EventKind::ResumeSession});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::BcbToggling);
        CHECK(ctx->vars.bcb_remaining == 6);
    }

    SECTION("Paused.feed(ResumeSession) in AcIec mode -> Charging directly (no BCB)") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        ctx->vars.pwm_duty_cycle = 50;
        Paused p{*ctx};
        auto result = p.feed(Event{EventKind::ResumeSession});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Charging);
        CHECK(ctx->vars.bcb_remaining == 0);
    }

    SECTION("Paused.feed(ResumeSession) with no session -> BcbToggling (preserves prior behavior)") {
        auto ctx = fx.make_ctx();
        Paused p{*ctx};
        auto result = p.feed(Event{EventKind::ResumeSession});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::BcbToggling);
        CHECK(ctx->vars.bcb_remaining == 6);
    }

    SECTION("Paused.feed(BcbToggle) without count defaults to 3 round-trips (6 edges) and -> BcbToggling") {
        auto ctx = fx.make_ctx();
        Paused p{*ctx};
        Event ev{EventKind::BcbToggle};
        ev.payload = api::BcbToggleParams{std::nullopt};
        auto result = p.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::BcbToggling);
        CHECK(ctx->vars.bcb_remaining == 6);
    }

    SECTION("Paused.feed(BcbToggle{count=4}) seeds bcb_remaining=8 and -> BcbToggling") {
        auto ctx = fx.make_ctx();
        Paused p{*ctx};
        Event ev{EventKind::BcbToggle};
        ev.payload = api::BcbToggleParams{4};
        auto result = p.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::BcbToggling);
        CHECK(ctx->vars.bcb_remaining == 8);
    }

    SECTION("Paused.feed(BcbToggle{count=1}) seeds 1 round-trip (2 edges) reaching V2GNegotiating") {
        auto ctx = fx.make_ctx();
        Paused p{*ctx};
        Event ev{EventKind::BcbToggle};
        ev.payload = api::BcbToggleParams{1};
        auto result = p.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::BcbToggling);
        CHECK(ctx->vars.bcb_remaining == 2);

        BcbToggling s{*ctx};
        s.enter();
        auto r1 = s.feed(Event{EventKind::StateDeadline});
        CHECK_FALSE(r1.new_state);
        auto r2 = s.feed(Event{EventKind::StateDeadline});
        REQUIRE(r2.new_state);
        CHECK(r2.new_state->get_id() == StateId::V2GNegotiating);
    }

    SECTION("Paused.feed(BcbToggle{count=0}) is rejected, stays in Paused") {
        auto ctx = fx.make_ctx();
        Paused p{*ctx};
        Event ev{EventKind::BcbToggle};
        ev.payload = api::BcbToggleParams{0};
        auto result = p.feed(ev);
        CHECK(result.new_state == nullptr);
    }

    SECTION("Paused.feed(BcbToggle{count=1001}) is rejected (above 1000 cap)") {
        // Guards `round_trips * 2` against signed-overflow UB and against a
        // pathologically long toggle loop. The cap is paranoia-only; 1001 is
        // the smallest value that must be rejected.
        auto ctx = fx.make_ctx();
        Paused p{*ctx};
        Event ev{EventKind::BcbToggle};
        ev.payload = api::BcbToggleParams{1001};
        auto result = p.feed(ev);
        CHECK(result.new_state == nullptr);
        CHECK(ctx->vars.bcb_remaining == 0);
    }
}

// The SECC needs time to wake after BCB. Restarting HLC before its PWM returns races the handshake.
TEST_CASE("EvController resume waits for PWM-running before iso_start_charging", "[evctl][group2]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::AcIso2);
    ctx->pending_car.payment = {api::CarPayment::EIM};
    ctx->vars.three_phases = true;
    ctx->pending_car.session.departure_time_s = 7200;
    ctx->pending_car.session.e_amount_wh = 25000;

    fsm::v2::FSM<StateBase> fsm{std::make_unique<Charging>(*ctx)};
    REQUIRE(fsm.get_current_state_id() == StateId::Charging);
    fsm.feed(Event{EventKind::PauseSession});
    REQUIRE(fsm.get_current_state_id() == StateId::Paused);

    // An AC pause tears the SLAC link down (D-LINK_TERMINATE -> UNMATCHED), so
    // the resume re-matches SLAC. apply_passthrough_vars sets slac_unmatched from
    // that event in production; set it directly here.
    ctx->vars.slac_unmatched = true;

    fsm.feed(Event{EventKind::ResumeSession});
    REQUIRE(fsm.get_current_state_id() == StateId::BcbToggling);
    fx.mocks.iso.clear();
    fx.timer.clear();

    for (int i = 0; i < 6; ++i) {
        fsm.feed(Event{EventKind::StateDeadline});
    }
    REQUIRE(fsm.get_current_state_id() == StateId::SlacMatching);
    fsm.feed(Event{SlacStatePayload{"MATCHED"}});
    REQUIRE(fsm.get_current_state_id() == StateId::V2GNegotiating);

    // On the resume path V2GNegotiating must defer start_charging until the
    // SECC re-applies the CP PWM: immediately after the BCB toggle start_charging
    // has NOT fired. The bounding deadline IS armed, though, so a SECC that
    // never re-applies PWM faults (V2GTimeout) instead of hanging.
    CHECK_FALSE(contains_substr(fx.mocks.iso.records, "start_charging"));
    CHECK(std::any_of(fx.timer.state_timer_arms.begin(), fx.timer.state_timer_arms.end(),
                      [](std::chrono::milliseconds ms) { return ms == std::chrono::seconds(60); }));

    fx.timer.clear();
    Event pwm{EventKind::BspMeasurement};
    pwm.payload = BspMeasurementPayload{50.0f, std::nullopt, ::types::board_support_common::ProximityPilot{}};
    fsm.feed(pwm);
    REQUIRE(fsm.get_current_state_id() == StateId::V2GNegotiating);
    CHECK(contains_substr(fx.mocks.iso.records, "start_charging(mode=AC_three_phase_core,"));
    CHECK(contains_substr(fx.mocks.iso.records, "departure_time=7200"));
    CHECK(contains_substr(fx.mocks.iso.records, "e_amount=25000)"));
    CHECK(fx.timer.state_timer_arms.empty());
    CHECK(fx.timer.state_timer_cancels == 1);

    fx.mocks.bsp.clear();
    fsm.feed(Event{EventKind::IsoNegotiation});
    fsm.feed(Event{IsoNegotiationEvt{IsoMilestone::PowerDeliveryStartSent}});
    REQUIRE(fsm.get_current_state_id() == StateId::Charging);
    CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=C)"));
    CHECK(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=true)"));
}

// DC variant of the resume test: on a DC resume the SECC re-runs CableCheck and
// waits for the EV contactor to close within its
// cable_check_relays_closed_timeout_s window. But the contactor must NOT close
// the instant V2GNegotiating is entered: the SECC has just been woken by the BCB
// edges and has not yet switched its CP PWM off / back on for the pause window.
// While the SECC's PWM is off it runs a 6 s C1 timer ("EV did not go back to
// state B after PWM was switched off") that force-powers-off under load if it
// sees the EV still at CP=C. So the EV holds CP=B through the pause + BCB wake +
// SLAC re-match AND through the PWM-running BspMeasurement (which only re-issues
// start_charging); it asserts CP=C only at ev_power_ready (ISO_POWER_READY),
// mirroring EvManager which holds CP=B until pwr_ready and then closes the
// contactor for the resume CableCheck. dc_power_on then enters Charging.
TEST_CASE("EvController DC resume closes contactor at IsoPowerReady, charges on IsoDcPowerOn", "[evctl][group2]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::DcIso2);
    ctx->pending_car.payment = {api::CarPayment::EIM};
    ctx->pending_car.session.departure_time_s = 7200;
    ctx->pending_car.session.e_amount_wh = 25000;

    fsm::v2::FSM<StateBase> fsm{std::make_unique<Charging>(*ctx)};
    REQUIRE(fsm.get_current_state_id() == StateId::Charging);
    fsm.feed(Event{EventKind::PauseSession});
    REQUIRE(fsm.get_current_state_id() == StateId::Paused);

    fsm.feed(Event{EventKind::ResumeSession});
    REQUIRE(fsm.get_current_state_id() == StateId::BcbToggling);
    fx.timer.clear();

    // A DC pause is a clean D-LINK_PAUSE: the SLAC link survives (slac_unmatched
    // stays false), so the resume routes straight to V2GNegotiating without
    // re-matching SLAC. Drive five BCB edges (still in BcbToggling), clear the
    // mocks, then the sixth edge transitions to V2GNegotiating so the assertions
    // below see only its enter().
    REQUIRE_FALSE(ctx->vars.slac_unmatched);
    for (int i = 0; i < 5; ++i) {
        fsm.feed(Event{EventKind::StateDeadline});
    }
    REQUIRE(fsm.get_current_state_id() == StateId::BcbToggling);
    fx.mocks.bsp.clear();
    fx.mocks.iso.clear();
    fsm.feed(Event{EventKind::StateDeadline});
    REQUIRE(fsm.get_current_state_id() == StateId::V2GNegotiating);

    // On entry the EV must hold CP=B, NOT CP=C: while the SECC's pause-window PWM
    // is off, presenting CP=C trips its 6 s C1 "powering off under load" timer and
    // it force-powers-off, so the resume hangs. start_charging is deferred until a
    // PWM-running BspMeasurement; CP=C is deferred until ev_power_ready.
    CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=C)"));
    CHECK_FALSE(contains_substr(fx.mocks.iso.records, "start_charging"));

    Event pwm{EventKind::BspMeasurement};
    pwm.payload = BspMeasurementPayload{50.0f, std::nullopt, ::types::board_support_common::ProximityPilot{}};
    fsm.feed(pwm);
    REQUIRE(fsm.get_current_state_id() == StateId::V2GNegotiating);
    CHECK(contains_substr(fx.mocks.iso.records, "start_charging"));
    CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=C)"));

    fsm.feed(Event{EventKind::IsoNegotiation});
    REQUIRE(fsm.get_current_state_id() == StateId::V2GNegotiating);
    REQUIRE(index_of_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=C)") >= 0);
    CHECK(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=true)"));

    fsm.feed(Event{EventKind::IsoDcPowerOn});
    REQUIRE(fsm.get_current_state_id() == StateId::Charging);
}

// An AC pause drops the data link. Resume must match SLAC again before negotiating V2G.
TEST_CASE("EvController AC resume re-matches SLAC when link was torn down", "[evctl][group2]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::AcIso2);
    ctx->pending_car.payment = {api::CarPayment::EIM};
    ctx->vars.three_phases = true;

    fsm::v2::FSM<StateBase> fsm{std::make_unique<Charging>(*ctx)};
    REQUIRE(fsm.get_current_state_id() == StateId::Charging);
    fsm.feed(Event{EventKind::PauseSession});
    REQUIRE(fsm.get_current_state_id() == StateId::Paused);

    // The AC pause tears the SLAC link down: the SECC emits a D-LINK_TERMINATE,
    // observed as a SLAC UNMATCHED state. EvCtlRuntime::apply_passthrough_vars
    // sets vars.slac_unmatched from that event before the FSM feed; emulate that
    // passthrough here (the FSM is driven directly in this test).
    ctx->vars.slac_unmatched = true;

    fsm.feed(Event{EventKind::ResumeSession});
    REQUIRE(fsm.get_current_state_id() == StateId::BcbToggling);
    fx.mocks.slac.clear();
    fx.timer.clear();

    for (int i = 0; i < 6; ++i) {
        fsm.feed(Event{EventKind::StateDeadline});
    }
    REQUIRE(fsm.get_current_state_id() == StateId::SlacMatching);
    REQUIRE(index_of_substr(fx.mocks.slac.records, "trigger_matching") >= 0);

    fx.mocks.iso.clear();
    fsm.feed(Event{SlacStatePayload{"MATCHED"}});
    REQUIRE(fsm.get_current_state_id() == StateId::V2GNegotiating);
    CHECK_FALSE(contains_substr(fx.mocks.iso.records, "start_charging"));
    CHECK_FALSE(ctx->vars.slac_unmatched);
}

// A DC pause retains the matched link. A second SLAC trigger would wait for a charger that is already matched.
TEST_CASE("EvController DC resume with intact SLAC goes straight to V2GNegotiating", "[evctl][group2]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::DcIso2);
    ctx->pending_car.payment = {api::CarPayment::EIM};
    ctx->pending_car.session.departure_time_s = 7200;
    ctx->pending_car.session.e_amount_wh = 25000;

    fsm::v2::FSM<StateBase> fsm{std::make_unique<Charging>(*ctx)};
    REQUIRE(fsm.get_current_state_id() == StateId::Charging);
    fsm.feed(Event{EventKind::PauseSession});
    REQUIRE(fsm.get_current_state_id() == StateId::Paused);

    fsm.feed(Event{EventKind::ResumeSession});
    REQUIRE(fsm.get_current_state_id() == StateId::BcbToggling);
    REQUIRE_FALSE(ctx->vars.slac_unmatched);
    fx.mocks.slac.clear();
    fx.mocks.iso.clear();
    fx.timer.clear();

    for (int i = 0; i < 6; ++i) {
        fsm.feed(Event{EventKind::StateDeadline});
    }
    REQUIRE(fsm.get_current_state_id() == StateId::V2GNegotiating);
    CHECK_FALSE(contains_substr(fx.mocks.slac.records, "trigger_matching"));
    CHECK_FALSE(contains_substr(fx.mocks.iso.records, "start_charging"));
}

// A late SessionStop from the paused session can tear down a newly matched link.
TEST_CASE("EvController resume defers BCB toggle until prior V2G session finished", "[evctl][group2]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::DcIso2);
    ctx->pending_car.payment = {api::CarPayment::EIM};
    ctx->vars.iso_session_active = true;

    Paused p{*ctx};

    auto deferred = p.feed(Event{EventKind::ResumeSession});
    CHECK(deferred.new_state == nullptr);
    CHECK(ctx->vars.bcb_remaining == 0);

    // The paused session finishes: EvCtlRuntime::apply_passthrough_vars clears
    // iso_session_active before the FSM feed (emulated here), then
    // IsoV2GFinished releases the deferred resume into BcbToggling.
    ctx->vars.iso_session_active = false;
    auto resumed = p.feed(Event{EventKind::IsoV2GFinished});
    REQUIRE(resumed.new_state);
    CHECK(resumed.new_state->get_id() == StateId::BcbToggling);
    CHECK(ctx->vars.bcb_remaining == 6);
}

// IsoV2GFinished without a pending resume keeps the EV in Paused, and applies
// the CP=B drop that enter() defers while a session is live. A later
// ResumeSession then takes the immediate path (iso_session_active is false).
TEST_CASE("EvController Paused IsoV2GFinished without pending resume holds in Paused", "[evctl][group2]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::DcIso2);
    ctx->pending_car.payment = {api::CarPayment::EIM};
    ctx->vars.iso_session_active = false;

    Paused p{*ctx};
    auto finished = p.feed(Event{EventKind::IsoV2GFinished});
    CHECK(finished.new_state == nullptr);
    CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=B)"));

    auto resumed = p.feed(Event{EventKind::ResumeSession});
    REQUIRE(resumed.new_state);
    CHECK(resumed.new_state->get_id() == StateId::BcbToggling);
    CHECK(ctx->vars.bcb_remaining == 6);
}

// A pause with a live HLC session does not drop CP in enter(). The EV holds C
// until PowerDelivery(Stop) is accepted (IsoPowerDeliveryStopped).
// IsoV2GFinished is the backstop for a session that ends without one, and it is
// that backstop, not the primary path, that this case exercises.
TEST_CASE("EvController Paused holds CP at C until the live V2G session finishes", "[evctl][group2]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::DcIso2);
    ctx->pending_car.payment = {api::CarPayment::EIM};
    ctx->vars.iso_session_active = true;

    Paused p{*ctx};
    p.enter();

    CHECK(contains_substr(fx.mocks.iso.records, "pause_charging()"));
    CHECK(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=false)"));
    CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=B)"));

    // apply_passthrough_vars clears iso_session_active before the FSM feed;
    // emulated here.
    ctx->vars.iso_session_active = false;
    fx.mocks.bsp.clear();
    auto done = p.feed(Event{EventKind::IsoV2GFinished});
    CHECK(done.new_state == nullptr);
    CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=B)"));
}

// With no live V2G session (AcIec, or a session that already finished before the
// pause), there is nothing to tear down gracefully, so Paused.enter drops CP to
// B immediately rather than waiting for an IsoV2GFinished that will never arrive.
TEST_CASE("EvController Paused drops CP immediately when no V2G session is live", "[evctl][group2]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::DcIso2);
    ctx->vars.iso_session_active = false;

    Paused p{*ctx};
    p.enter();
    CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=B)"));
    CHECK(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=false)"));
}

// Companion to the resume test: if the SECC never re-applies PWM after the BCB
// wake-up, the bounding deadline (armed on the deferred V2GNegotiating::enter)
// must surface a V2GTimeout Faulted state rather than hang the resume forever.
TEST_CASE("EvController resume faults with V2GTimeout if PWM never returns", "[evctl][group2]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::AcIso2);
    ctx->pending_car.payment = {api::CarPayment::EIM};
    ctx->vars.three_phases = true;

    fsm::v2::FSM<StateBase> fsm{std::make_unique<Charging>(*ctx)};
    fsm.feed(Event{EventKind::PauseSession});
    ctx->vars.slac_unmatched = true;
    fsm.feed(Event{EventKind::ResumeSession});
    REQUIRE(fsm.get_current_state_id() == StateId::BcbToggling);
    fx.mocks.iso.clear();
    for (int i = 0; i < 6; ++i) {
        fsm.feed(Event{EventKind::StateDeadline});
    }
    REQUIRE(fsm.get_current_state_id() == StateId::SlacMatching);
    fsm.feed(Event{SlacStatePayload{"MATCHED"}});
    REQUIRE(fsm.get_current_state_id() == StateId::V2GNegotiating);

    CHECK_FALSE(contains_substr(fx.mocks.iso.records, "start_charging"));
    fsm.feed(Event{EventKind::StateDeadline});
    REQUIRE(fsm.get_current_state_id() == StateId::Faulted);
    REQUIRE(ctx->vars.last_fault.has_value());
    CHECK(value_of(ctx->vars.last_fault).type == api::FaultType::V2GTimeout);
}

TEST_CASE("A basic EV pause waits for nominal PWM and uses no BCB", "[evctl][basic-pause]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ensure_session(*ctx).selected = api::Selected{api::CarProtocol::IEC61851, api::CarService::AC, {}};
    Paused paused{*ctx};
    paused.enter();
    CHECK(fx.timer.state_timer_arms.empty());
    CHECK_FALSE(paused.feed(Event{api::BcbToggleParams{2}}).new_state);
    ctx->vars.pwm_duty_cycle = 100;
    const auto resumed = paused.feed(Event{ResumeSessionCmd{}}).new_state;
    REQUIRE(resumed);
    CHECK(resumed->get_id() == StateId::ChargingPwmPaused);
}
