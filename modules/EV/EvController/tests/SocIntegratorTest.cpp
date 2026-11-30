// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
//
// Parity tests for SocIntegrator vs CarSimulation::simulate_soc, whose private peer
// dependencies keep it out of this translation unit, so the golden values are computed
// by hand from the same formula.
//
// Two deliberate divergences, both for BPT / V2X discharge: it always integrates, dropping
// EvManager's "skip accumulation when already over capacity" short-circuit that silently
// dropped discharge energy when starting above capacity, and it hard-clamps
// battery_charge_wh to [0, capacity] so underflow on discharge is handled like overshoot.

#include "../main/SocIntegrator.hpp"
#include "../main/EvCtlRuntime.hpp"
#include "../main/FsmContext.hpp"
#include "../main/states/Charging.hpp"
#include "../main/states/Unplugged.hpp"
#include "TestFixture.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <cmath>
#include <string>

using namespace module;
using namespace module::test;
namespace api = everest::lib::API::V1_0::types::ev_controller;

namespace {

constexpr double MS_FACTOR = (1.0 / 60.0 / 60.0 / 1000.0);

// Replicate the reference formula in test-side scope so the golden values can
// be derived from the same constants the production integrator uses.
double reference_power(api::ChargeMode mode, double current_a, double ac_voltage, bool three_phases,
                       double dc_target_current, double dc_target_voltage) {
    switch (mode) {
    case api::ChargeMode::AcIec:
    case api::ChargeMode::AcIso2:
    case api::ChargeMode::AcIsoD20DerIec:
    case api::ChargeMode::AcIsoD20DerSae:
    case api::ChargeMode::AcIsoD20:
        return current_a * ac_voltage * (three_phases ? 3.0 : 1.0);
    case api::ChargeMode::DcIso2:
    case api::ChargeMode::DcIsoD20:
        return dc_target_current * dc_target_voltage;
    }
    return 0.0;
}

// Predicate to assert an Event of a given kind was enqueued.
bool event_kind_enqueued(const std::vector<module::Event>& evs, module::EventKind k) {
    return std::any_of(evs.begin(), evs.end(), [k](const module::Event& ev) { return kind_of(ev) == k; });
}

} // namespace

TEST_CASE("SocIntegrator parity with EvManager simulate_soc", "[evctl][soc]") {
    using Catch::Matchers::WithinAbs;
    constexpr float kTol = 1e-3f; // float arithmetic + Wh<->% conversion noise

    SECTION("AC parity across mode / current / phases / tick") {
        struct AcParityCase {
            const char* name;
            api::ChargeMode mode;
            float current_a;
            bool three_phases;
            int tick_ms;
        };
        auto tc = GENERATE(values<AcParityCase>({
            {"AC DER Iec three-phase", api::ChargeMode::AcIsoD20DerIec, 32.0f, true, 1000},
            {"AC DER Sae three-phase", api::ChargeMode::AcIsoD20DerSae, 32.0f, true, 1000},
            {"AC DER Iec single-phase", api::ChargeMode::AcIsoD20DerIec, 16.0f, false, 100},
            {"AC DER Sae single-phase", api::ChargeMode::AcIsoD20DerSae, 16.0f, false, 100},
            {"AcIec + 16A + 1-phase + 230V + 1000ms tick", api::ChargeMode::AcIec, 16.0f, false, 1000},
            {"AcIec + 32A + 3-phase + 230V + 1000ms tick", api::ChargeMode::AcIec, 32.0f, true, 1000},
            {"AcIso2 + 16A + 3-phase + 230V + 100ms tick", api::ChargeMode::AcIso2, 16.0f, true, 100},
            {"AcIso2 + 16A + 1-phase + 230V + 1000ms tick", api::ChargeMode::AcIso2, 16.0f, false, 1000},
            {"AcIsoD20 + 32A + 3-phase + 230V + 1000ms tick", api::ChargeMode::AcIsoD20, 32.0f, true, 1000},
            {"AcIsoD20 + 16A + 1-phase + 230V + 100ms tick", api::ChargeMode::AcIsoD20, 16.0f, false, 100},
        }));
        CAPTURE(tc.name);

        TestFixture fx;
        fx.profile["ac"]["nominal_voltage"] = 230.0;
        fx.profile["ac"]["max_current_a"] = 32;
        fx.profile["ac"]["max_charge_power_w"] = 22080;
        fx.cfg.tick_interval_ms = tc.tick_ms;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, tc.mode);
        ctx->vars.charging_current_a = tc.current_a;
        ctx->vars.three_phases = tc.three_phases;
        ctx->vars.pwm_duty_cycle = 5;
        const float initial_charge = ctx->vars.battery_charge_wh; // 18000 (30% of 60000)

        const double power =
            reference_power(tc.mode, static_cast<double>(tc.current_a), 230.0, tc.three_phases, 0.0, 0.0);
        const double factor = MS_FACTOR * static_cast<double>(tc.tick_ms);
        const double expected_charge = static_cast<double>(initial_charge) + power * factor;
        const double expected_soc = expected_charge / 60000.0 * 100.0;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK_THAT(ctx->vars.battery_charge_wh, WithinAbs(expected_charge, kTol));
        CHECK_THAT(ctx->vars.soc_pct, WithinAbs(static_cast<float>(expected_soc), kTol));
    }

    SECTION("DcIso2 live 125A/400V from EvInfo + 100ms tick + iso_update_soc record") {
        TestFixture fx;
        fx.profile["dc"]["target_current_a"] = 125;
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.cfg.tick_interval_ms = 100;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        const float initial_charge = ctx->vars.battery_charge_wh; // 18000

        // Voltage is seeded from cfg.dc_target_voltage; no live present current
        // has arrived yet (optional is nullopt), so emulate the passthrough that
        // EvCtlRuntime::apply_passthrough_vars performs to deliver 125 A.
        REQUIRE_FALSE(ctx->vars.evse_dc_present_current_a.has_value());
        REQUIRE(ctx->vars.dc_present_voltage_v == 400.0f);
        ctx->vars.evse_dc_present_current_a = 125.0f;

        // Golden: power = 125 * 400 = 50000 W; factor = 100/3600000; delta ≈ 1.3889 Wh
        const double power = reference_power(api::ChargeMode::DcIso2, 0.0, 0.0, false, 125.0, 400.0);
        const double factor = MS_FACTOR * 100.0;
        const double expected_charge = static_cast<double>(initial_charge) + power * factor;
        const double expected_soc = expected_charge / 60000.0 * 100.0;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK_THAT(ctx->vars.battery_charge_wh, WithinAbs(expected_charge, kTol));
        CHECK_THAT(ctx->vars.soc_pct, WithinAbs(static_cast<float>(expected_soc), kTol));
        // iso_update_soc routed through PeerActions (wired in TestFixture).
        CHECK(contains_substr(fx.mocks.iso.records, "update_soc("));
    }

    SECTION("DC with no live present current integrates open-loop from cfg.dc_target_current") {
        // With no live EvInfo passthrough the present-current optional is
        // nullopt, so the integrator falls back open-loop to the configured
        // dc_target_current (clamped to dc_max_current_limit) times the seeded
        // present voltage. This keeps DC SoC advancing on a SIL run where no
        // peer EvInfo producer is wired.
        TestFixture fx;
        fx.profile["dc"]["target_current_a"] = 125;
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.profile["dc"]["max_current_a"] = 300; // >= dc_target_current, no clamp
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        // No live present current: fallback uses cfg.dc_target_current = 125 A.
        REQUIRE_FALSE(ctx->vars.evse_dc_present_current_a.has_value());
        REQUIRE(ctx->vars.dc_present_voltage_v == 400.0f);
        const float initial_charge = ctx->vars.battery_charge_wh;

        // power = 125 * 400 = 50000 W; factor = 1000/3600000 = 1/3600 h;
        // delta = 50000/3600 ≈ 13.889 Wh.
        const double power = 125.0 * 400.0;
        const double factor = MS_FACTOR * 1000.0;
        const double expected_charge = static_cast<double>(initial_charge) + power * factor;
        const double expected_soc = expected_charge / 60000.0 * 100.0;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK_THAT(ctx->vars.battery_charge_wh, WithinAbs(expected_charge, kTol));
        CHECK(ctx->vars.battery_charge_wh > initial_charge);
        CHECK_THAT(ctx->vars.soc_pct, WithinAbs(static_cast<float>(expected_soc), kTol));
    }

    SECTION("live present current overrides open-loop fallback") {
        TestFixture fx;
        fx.profile["dc"]["target_current_a"] = 125;
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.profile["dc"]["max_current_a"] = 300;
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        // A live present current is reported: it must win over the cfg fallback.
        ctx->vars.evse_dc_present_current_a = 60.0f;
        ctx->vars.dc_present_voltage_v = 500.0f;
        const float initial_charge = ctx->vars.battery_charge_wh;

        // Golden uses live current, not cfg: power = 60 * 500 = 30000 W (NOT
        // the cfg 125 * 400 = 50000 W fallback).
        const double power = 60.0 * 500.0;
        const double factor = MS_FACTOR * 1000.0;
        const double expected_charge = static_cast<double>(initial_charge) + power * factor;
        const double expected_soc = expected_charge / 60000.0 * 100.0;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK_THAT(ctx->vars.battery_charge_wh, WithinAbs(expected_charge, kTol));
        CHECK_THAT(ctx->vars.soc_pct, WithinAbs(static_cast<float>(expected_soc), kTol));
    }

    SECTION("fallback clamps cfg.dc_target_current to dc_max_current_limit") {
        TestFixture fx;
        fx.profile["dc"]["target_current_a"] = 300; // above the limit
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.profile["dc"]["max_current_a"] = 200; // open-loop ceiling
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        // No live present current: fallback clamps 300 -> 200 A.
        REQUIRE_FALSE(ctx->vars.evse_dc_present_current_a.has_value());
        const float initial_charge = ctx->vars.battery_charge_wh;

        // power = 200 * dc_present_voltage_v = 200 * 400 = 80000 W.
        const double power = 200.0 * static_cast<double>(ctx->vars.dc_present_voltage_v);
        const double factor = MS_FACTOR * 1000.0;
        const double expected_charge = static_cast<double>(initial_charge) + power * factor;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK_THAT(ctx->vars.battery_charge_wh, WithinAbs(expected_charge, kTol));
    }

    SECTION("DcIso2 uses live evse_dc_present_current_a / dc_present_voltage_v over cfg") {
        TestFixture fx;
        fx.profile["dc"]["target_current_a"] = 125;
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        // Peer EvInfo passthrough (apply_passthrough_vars in EvCtlRuntime)
        // reports a live present current at runtime; emulate that here.
        ctx->vars.evse_dc_present_current_a = 60.0f;
        ctx->vars.dc_present_voltage_v = 500.0f;
        const float initial_charge = ctx->vars.battery_charge_wh;

        // Golden uses live vars, not cfg: power = 60 * 500 = 30000 W.
        const double power = 60.0 * 500.0;
        const double factor = MS_FACTOR * 1000.0;
        const double expected_charge = static_cast<double>(initial_charge) + power * factor;
        const double expected_soc = expected_charge / 60000.0 * 100.0;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK_THAT(ctx->vars.battery_charge_wh, WithinAbs(expected_charge, kTol));
        CHECK_THAT(ctx->vars.soc_pct, WithinAbs(static_cast<float>(expected_soc), kTol));
    }

    SECTION("DcIsoD20 uses live evse_dc_present_current_a / dc_present_voltage_v over cfg") {
        TestFixture fx;
        fx.profile["dc"]["target_current_a"] = 200;
        fx.profile["dc"]["target_voltage_v"] = 800;
        fx.cfg.tick_interval_ms = 100;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIsoD20);
        ctx->vars.evse_dc_present_current_a = 150.0f;
        ctx->vars.dc_present_voltage_v = 700.0f;
        const float initial_charge = ctx->vars.battery_charge_wh;

        const double power = 150.0 * 700.0;
        const double factor = MS_FACTOR * 100.0;
        const double expected_charge = static_cast<double>(initial_charge) + power * factor;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK_THAT(ctx->vars.battery_charge_wh, WithinAbs(expected_charge, kTol));
    }

    SECTION("DcIso2 with zero live present current yields no SoC delta") {
        TestFixture fx;
        fx.profile["dc"]["target_current_a"] = 125;
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        // An explicit live 0 A reading (not nullopt) must win over the cfg
        // fallback, so a measured-zero-current EVSE delivers no energy.
        ctx->vars.evse_dc_present_current_a = 0.0f;
        ctx->vars.dc_present_voltage_v = 400.0f;
        const float initial_charge = ctx->vars.battery_charge_wh;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK_THAT(ctx->vars.battery_charge_wh, WithinAbs(initial_charge, kTol));
    }

    // BPT / V2X discharge: negative current in vars represents reverse-power
    // flow from EV to EVSE. The integrator multiplies current * voltage
    // unchanged, so negative current produces negative power and reduces SoC.
    SECTION("DcIso2 negative live current discharges SoC") {
        TestFixture fx;
        fx.profile["dc"]["target_current_a"] = 125;
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ensure_session(*ctx).selected->service = api::CarService::DC_BPT;
        ctx->vars.evse_dc_present_current_a = -60.0f;
        ctx->vars.dc_present_voltage_v = 500.0f;
        const float initial_charge = ctx->vars.battery_charge_wh;

        const double power = -60.0 * 500.0;
        const double factor = MS_FACTOR * 1000.0;
        const double expected_charge = static_cast<double>(initial_charge) + power * factor;
        const double expected_soc = expected_charge / 60000.0 * 100.0;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK_THAT(ctx->vars.battery_charge_wh, WithinAbs(expected_charge, kTol));
        CHECK_THAT(ctx->vars.soc_pct, WithinAbs(static_cast<float>(expected_soc), kTol));
    }

    SECTION("DcIsoD20 negative live current discharges SoC") {
        TestFixture fx;
        fx.cfg.tick_interval_ms = 100;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIsoD20);
        ensure_session(*ctx).selected->service = api::CarService::DC_BPT;
        ctx->vars.evse_dc_present_current_a = -150.0f;
        ctx->vars.dc_present_voltage_v = 700.0f;
        const float initial_charge = ctx->vars.battery_charge_wh;

        const double power = -150.0 * 700.0;
        const double factor = MS_FACTOR * 100.0;
        const double expected_charge = static_cast<double>(initial_charge) + power * factor;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK_THAT(ctx->vars.battery_charge_wh, WithinAbs(expected_charge, kTol));
    }

    SECTION("AcIso2 negative charging_current_a discharges SoC") {
        TestFixture fx;
        fx.profile["ac"]["nominal_voltage"] = 230.0;
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIso2);
        ensure_session(*ctx).selected->service = api::CarService::AC_BPT;
        ctx->vars.charging_current_a = -10.0f;
        ctx->vars.three_phases = true;
        ctx->vars.pwm_duty_cycle = 5;
        const float initial_charge = ctx->vars.battery_charge_wh;

        const double power = -10.0 * 230.0 * 3.0;
        const double factor = MS_FACTOR * 1000.0;
        const double expected_charge = static_cast<double>(initial_charge) + power * factor;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK_THAT(ctx->vars.battery_charge_wh, WithinAbs(expected_charge, kTol));
        CHECK(ctx->vars.battery_charge_wh < initial_charge);
    }

    // The EV's desired current is retained in charging_current_a, but the
    // EVSE-communicated ceiling caps what is actually delivered. SoC must
    // integrate the applied (delivered) current = min(desired, ceiling), not
    // the unclamped desired, mirroring the DC delivered-current path.
    SECTION("AC: zero EVSE ceiling delivers ~0 energy despite nonzero desired") {
        TestFixture fx;
        fx.profile["ac"]["nominal_voltage"] = 230.0;
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIso2);
        ctx->vars.charging_current_a = 16.0f; // EV desired
        ctx->vars.three_phases = true;
        ctx->vars.evse_ac_max_current_a = 0.0f; // EVSE ceiling: deliver nothing
        ctx->vars.pwm_duty_cycle = 5;
        const float initial_charge = ctx->vars.battery_charge_wh;

        power_flowing(*ctx);
        soc_step(*ctx);

        // Applied current is min(16, 0) = 0, so no energy is delivered.
        CHECK_THAT(ctx->vars.battery_charge_wh, WithinAbs(initial_charge, kTol));
    }

    SECTION("AC: EVSE ceiling below desired integrates the clamped current") {
        TestFixture fx;
        fx.profile["ac"]["nominal_voltage"] = 230.0;
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIso2);
        ctx->vars.charging_current_a = 16.0f; // EV desired
        ctx->vars.three_phases = true;
        ctx->vars.evse_ac_max_current_a = 8.0f; // EVSE ceiling below desired
        ctx->vars.pwm_duty_cycle = 5;
        const float initial_charge = ctx->vars.battery_charge_wh;

        // Applied = min(16, 8) = 8 A; power = 8 * 230 * 3.
        const double power = 8.0 * 230.0 * 3.0;
        const double factor = MS_FACTOR * 1000.0;
        const double expected_charge = static_cast<double>(initial_charge) + power * factor;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK_THAT(ctx->vars.battery_charge_wh, WithinAbs(expected_charge, kTol));
    }

    SECTION("AC: EVSE ceiling above desired integrates the desired, not the ceiling") {
        // Discriminator: desired 8 A under a 16 A ceiling must integrate at 8 A
        // (the desired), not 16 A. Catches a regression where the helper
        // returned the raw ceiling instead of min(desired, ceiling).
        TestFixture fx;
        fx.profile["ac"]["nominal_voltage"] = 230.0;
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIso2);
        ctx->vars.charging_current_a = 8.0f; // EV desired below the ceiling
        ctx->vars.three_phases = true;
        ctx->vars.evse_ac_max_current_a = 16.0f; // ceiling above desired
        ctx->vars.pwm_duty_cycle = 5;
        const float initial_charge = ctx->vars.battery_charge_wh;

        // Applied = min(8, 16) = 8 A; power = 8 * 230 * 3.
        const double power = 8.0 * 230.0 * 3.0;
        const double factor = MS_FACTOR * 1000.0;
        const double expected_charge = static_cast<double>(initial_charge) + power * factor;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK_THAT(ctx->vars.battery_charge_wh, WithinAbs(expected_charge, kTol));
    }

    SECTION("Discharge from near-empty floors at 0 (no underflow)") {
        TestFixture fx;
        fx.profile["battery"]["discharge_min_soc_pct"] = 0;
        fx.profile["dc"]["target_current_a"] = 125;
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ensure_session(*ctx).selected->service = api::CarService::DC_BPT;
        ctx->vars.evse_dc_present_current_a = -125.0f;
        ctx->vars.dc_present_voltage_v = 400.0f;
        ctx->vars.battery_charge_wh = 5.0f; // far less than a single-tick discharge

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK(ctx->vars.battery_charge_wh == 0.0f);
        CHECK_THAT(ctx->vars.soc_pct, WithinAbs(0.0f, kTol));
    }

    SECTION("Discharge from over-capacity drains by the integrated amount") {
        // Inverse of the existing overshoot-then-clamp case: when battery is
        // already above capacity AND discharging, the integrator must still
        // subtract energy from the over-capacity starting point rather than
        // short-circuit to capacity and silently drop the discharged energy.
        TestFixture fx;
        fx.profile["dc"]["target_current_a"] = 125;
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ensure_session(*ctx).selected->service = api::CarService::DC_BPT;
        ctx->vars.evse_dc_present_current_a = -10.0f;
        ctx->vars.dc_present_voltage_v = 400.0f;
        ctx->vars.battery_charge_wh = ctx->vars.battery_capacity_wh + 50.0f;
        const float starting_charge = ctx->vars.battery_charge_wh;

        // power = -10 * 400 = -4000 W; factor = 1/3600; delta = -1.1111 Wh.
        // Expected = 60050 - 1.1111 = 60048.889; still above 60000 capacity,
        // so the post-clamp brings it down to capacity = 60000.
        const double power = -10.0 * 400.0;
        const double factor = MS_FACTOR * 1000.0;
        const double integrated = static_cast<double>(starting_charge) + power * factor;
        const double expected_charge = std::min(integrated, static_cast<double>(ctx->vars.battery_capacity_wh));

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK_THAT(ctx->vars.battery_charge_wh, WithinAbs(expected_charge, kTol));
    }

    SECTION("Deep discharge from over-capacity drops below capacity") {
        // Strict case: over-capacity start + discharge larger than the
        // over-capacity headroom must integrate fully, landing below capacity.
        // The short-circuit-to-capacity branch on the legacy path silently
        // ignored discharge here.
        TestFixture fx;
        fx.profile["dc"]["target_current_a"] = 125;
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ensure_session(*ctx).selected->service = api::CarService::DC_BPT;
        ctx->vars.evse_dc_present_current_a = -125.0f;
        ctx->vars.dc_present_voltage_v = 400.0f;
        ctx->vars.battery_charge_wh = ctx->vars.battery_capacity_wh + 5.0f;
        const float starting_charge = ctx->vars.battery_charge_wh;

        // power = -50000 W; delta = -13.889 Wh; expected = 60005 - 13.889 = 59991.111
        const double power = -125.0 * 400.0;
        const double factor = MS_FACTOR * 1000.0;
        const double expected_charge = static_cast<double>(starting_charge) + power * factor;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK_THAT(ctx->vars.battery_charge_wh, WithinAbs(expected_charge, kTol));
        CHECK(ctx->vars.battery_charge_wh < ctx->vars.battery_capacity_wh);
    }

    SECTION("Battery clamps to capacity on overshoot") {
        TestFixture fx;
        fx.profile["dc"]["target_current_a"] = 125;
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        // EvInfo passthrough delivers the full DC current this tick.
        ctx->vars.evse_dc_present_current_a = 125.0f;
        ctx->vars.battery_charge_wh = ctx->vars.battery_capacity_wh - 10.0f; // 59990

        // delta = 50000 / 3600 ≈ 13.89 Wh -> would push past capacity.
        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK(ctx->vars.battery_charge_wh == ctx->vars.battery_capacity_wh);
        CHECK_THAT(ctx->vars.soc_pct, WithinAbs(100.0f, kTol));
    }

    SECTION("Battery already over capacity stays clamped, no accumulation") {
        TestFixture fx;
        fx.profile["dc"]["target_current_a"] = 125;
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        // Start above capacity, which is where EvManager short-circuits.
        ctx->vars.battery_charge_wh = ctx->vars.battery_capacity_wh + 50.0f;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK(ctx->vars.battery_charge_wh == ctx->vars.battery_capacity_wh);
        CHECK_THAT(ctx->vars.soc_pct, WithinAbs(100.0f, kTol));
    }

    SECTION("Low charge first tick does not underflow") {
        TestFixture fx;
        fx.profile["ac"]["nominal_voltage"] = 230.0;
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        ctx->vars.charging_current_a = 16.0f;
        ctx->vars.three_phases = false;
        ctx->vars.battery_charge_wh = 5.0f;
        ctx->vars.pwm_duty_cycle = 5;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK(ctx->vars.battery_charge_wh > 5.0f);
        CHECK(ctx->vars.battery_charge_wh >= 0.0f);
        CHECK(ctx->vars.soc_pct > 0.0f);
    }

    SECTION("AcIec mode still routes iso_update_soc through PeerActions when peer is wired") {
        // In AcIec mode the production runtime wires iso_update_soc identically
        // to other modes (the action exists on PeerActions); the AcIec semantic
        // difference is that no ISO 15118 session is started. The integrator
        // still calls iso_update_soc; the test verifies this by checking the
        // mock records.
        TestFixture fx;
        fx.profile["ac"]["nominal_voltage"] = 230.0;
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        ctx->vars.charging_current_a = 16.0f;
        ctx->vars.three_phases = false;

        power_flowing(*ctx);
        soc_step(*ctx);

        // Even in AcIec the integrator calls iso_update_soc; the runtime's
        // iso_update_soc action will be unset in AcIec scenarios at the
        // EvCtlRuntime layer, but at the FsmContext layer we still route it.
        // The silent-no-op contract sits at the PeerActions function-pointer
        // level.
        CHECK(contains_substr(fx.mocks.iso.records, "update_soc("));
    }

    SECTION("step publishes ev_info on the external topic") {
        TestFixture fx;
        fx.profile["ac"]["nominal_voltage"] = 230.0;
        fx.cfg.tick_interval_ms = 100;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIso2);
        ctx->vars.charging_current_a = 16.0f;
        ctx->vars.three_phases = true;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK(topic_recorded(fx.sink, fx.topics.everest_to_extern("ev_info")));
    }

    SECTION("step publishes ev_info on the internal side") {
        TestFixture fx;
        fx.profile["ac"]["nominal_voltage"] = 230.0;
        fx.cfg.tick_interval_ms = 100;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIso2);
        ctx->vars.charging_current_a = 16.0f;
        ctx->vars.three_phases = true;
        const int before = fx.mocks.internal_ev_info_count;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK(fx.mocks.internal_ev_info_count == before + 1);
    }

    SECTION("No charge_mode set: SoC remains unchanged") {
        TestFixture fx;
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        clear_session(*ctx);
        const float initial_charge = ctx->vars.battery_charge_wh;
        const float initial_soc = ctx->vars.soc_pct;

        power_flowing(*ctx);
        soc_step(*ctx);

        // power = 0 -> no charge delta; soc may re-derive from charge but
        // initial soc_pct was already (charge/capacity)*100, so identity.
        CHECK_THAT(ctx->vars.battery_charge_wh, WithinAbs(initial_charge, kTol));
        CHECK_THAT(ctx->vars.soc_pct, WithinAbs(initial_soc, kTol));
    }

    SECTION("Zero battery_capacity_wh: SoC stays finite, integrator bails out") {
        // A misconfigured cfg.dc_energy_capacity (= 0) would divide by zero
        // when deriving SoC. The integrator must bail out before publishing
        // a NaN SoC on e2m/ev_info and must not enqueue a StopSession on
        // the resulting non-comparable threshold check.
        TestFixture fx;
        fx.profile["dc"]["target_current_a"] = 125;
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.cfg.tick_interval_ms = 1000;
        fx.profile["behaviors"]["at_target"] = "stop";
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ctx->vars.battery_capacity_wh = 0.0f;
        ctx->vars.battery_charge_wh = 0.0f;
        ctx->vars.soc_pct = 0.0f;
        ctx->vars.target_stop_queued = false;
        fx.timer.enqueued_events.clear();

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK_FALSE(std::isnan(ctx->vars.soc_pct));
        CHECK_FALSE(std::isnan(ctx->vars.battery_charge_wh));
        CHECK_FALSE(event_kind_enqueued(fx.timer.enqueued_events, module::EventKind::StopSession));
    }

    SECTION("Negative battery_capacity_wh: SoC stays finite, integrator bails out") {
        TestFixture fx;
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ctx->vars.battery_capacity_wh = -1.0f;
        ctx->vars.battery_charge_wh = 0.0f;
        ctx->vars.soc_pct = 0.0f;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK_FALSE(std::isnan(ctx->vars.soc_pct));
        CHECK_FALSE(std::isnan(ctx->vars.battery_charge_wh));
    }
}

TEST_CASE("SocIntegrator on_battery_full policy", "[evctl][soc]") {
    using Catch::Matchers::WithinAbs;
    constexpr float kTol = 1e-3f;

    SECTION("idle_at_full: at cap with positive power, zero accumulation, no event") {
        TestFixture fx;
        fx.profile["dc"]["target_current_a"] = 125;
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.cfg.tick_interval_ms = 1000;
        fx.profile["behaviors"]["at_target"] = "idle";
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ctx->vars.battery_charge_wh = ctx->vars.battery_capacity_wh;
        ctx->vars.soc_pct = 100.0f;
        ctx->vars.target_stop_queued = true;
        const float starting_charge = ctx->vars.battery_charge_wh;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK_THAT(ctx->vars.battery_charge_wh, WithinAbs(starting_charge, kTol));
        CHECK(fx.timer.enqueued_events.empty());
    }

    SECTION("idle_at_full: discharge from full still subtracts energy") {
        TestFixture fx;
        fx.profile["dc"]["target_current_a"] = 125;
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.cfg.tick_interval_ms = 1000;
        fx.profile["behaviors"]["at_target"] = "idle";
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ensure_session(*ctx).selected->service = api::CarService::DC_BPT;
        ctx->vars.evse_dc_present_current_a = -100.0f;
        ctx->vars.dc_present_voltage_v = 400.0f;
        ctx->vars.battery_charge_wh = ctx->vars.battery_capacity_wh;
        ctx->vars.soc_pct = 100.0f;
        ctx->vars.target_stop_queued = true;
        const float starting_charge = ctx->vars.battery_charge_wh;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK(ctx->vars.battery_charge_wh < starting_charge);
        CHECK(fx.timer.enqueued_events.empty());
    }

    SECTION("stop_session: rising edge enqueues StopSession") {
        TestFixture fx;
        fx.profile["dc"]["target_current_a"] = 125;
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.cfg.tick_interval_ms = 1000;
        fx.profile["behaviors"]["at_target"] = "stop";
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        // EvInfo passthrough delivers the full DC current this tick.
        ctx->vars.evse_dc_present_current_a = 125.0f;
        // Start just below capacity so the integrator crosses the threshold
        // this tick: delta = 50000 * 1/3600 = 13.89 Wh > 10 Wh headroom.
        ctx->vars.battery_charge_wh = ctx->vars.battery_capacity_wh - 10.0f;
        ctx->vars.target_stop_queued = false;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK(event_kind_enqueued(fx.timer.enqueued_events, module::EventKind::StopSession));
        CHECK(ctx->vars.target_stop_queued);
    }

    SECTION("stop_session: no refire on subsequent ticks while still full") {
        TestFixture fx;
        fx.profile["dc"]["target_current_a"] = 125;
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.cfg.tick_interval_ms = 1000;
        fx.profile["behaviors"]["at_target"] = "stop";
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ctx->vars.battery_charge_wh = ctx->vars.battery_capacity_wh;
        ctx->vars.soc_pct = 100.0f;
        ctx->vars.target_stop_queued = true;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK_FALSE(event_kind_enqueued(fx.timer.enqueued_events, module::EventKind::StopSession));
    }

    SECTION("battery_full_threshold_pct=80 fires policy at 80%, not 100%") {
        TestFixture fx;
        fx.profile["dc"]["target_current_a"] = 125;
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.cfg.tick_interval_ms = 1000;
        fx.profile["behaviors"]["at_target"] = "stop";
        fx.profile["battery"]["target_soc_pct"] = 80.0;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        // EvInfo passthrough delivers the full DC current this tick.
        ctx->vars.evse_dc_present_current_a = 125.0f;
        // 79% start: 47400 Wh of 60000. Cross to 80% (48000) requires +600.
        // Per-tick delta at 50000 W * 1s = 13.89 Wh; need many ticks. Skip
        // by setting charge just below threshold so a single tick crosses.
        ctx->vars.battery_charge_wh = 47990.0f;
        ctx->vars.soc_pct = 79.983f;
        ctx->vars.target_stop_queued = false;

        power_flowing(*ctx);
        soc_step(*ctx);

        CHECK(event_kind_enqueued(fx.timer.enqueued_events, module::EventKind::StopSession));
    }

    SECTION("crossing tick lands exactly at threshold, no one-tick overshoot") {
        // threshold 80% of 60000 = 48000 Wh. Start at 47990 (just under) so a
        // single 50000 W * 1 s = 13.89 Wh tick crosses. Pre-fix the integrator
        // accumulated the whole delta (48003.89) before the policy engaged the
        // next tick; post-fix it trims to exactly 48000 on the crossing tick.
        TestFixture fx;
        fx.profile["dc"]["target_current_a"] = 125;
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.cfg.tick_interval_ms = 1000;
        fx.profile["behaviors"]["at_target"] = "stop";
        fx.profile["battery"]["target_soc_pct"] = 80.0;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        // EvInfo passthrough delivers the full DC current this tick.
        ctx->vars.evse_dc_present_current_a = 125.0f;
        ctx->vars.battery_charge_wh = 47990.0f;
        ctx->vars.soc_pct = 79.983f;
        ctx->vars.target_stop_queued = false;

        power_flowing(*ctx);
        soc_step(*ctx);

        const float threshold_wh = 0.80f * ctx->vars.battery_capacity_wh; // 48000
        CHECK_THAT(ctx->vars.battery_charge_wh, WithinAbs(threshold_wh, kTol));
        CHECK(ctx->vars.battery_charge_wh <= threshold_wh + kTol);
        CHECK_THAT(ctx->vars.soc_pct, WithinAbs(80.0f, 1e-2f));
        CHECK(event_kind_enqueued(fx.timer.enqueued_events, module::EventKind::StopSession));
    }

    SECTION("Edge re-arms after SoC drops below threshold") {
        TestFixture fx;
        fx.profile["dc"]["target_current_a"] = 125;
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.cfg.tick_interval_ms = 1000;
        fx.profile["behaviors"]["at_target"] = "stop";
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        // Already full, target_stop_queued latched.
        ctx->vars.battery_charge_wh = ctx->vars.battery_capacity_wh - 5000.0f;
        ctx->vars.soc_pct = 91.667f; // forced below 100 for the test
        ctx->vars.target_stop_queued = true;

        // Switch to discharge to drop SoC below threshold this tick.
        ctx->vars.evse_dc_present_current_a = -125.0f;
        power_flowing(*ctx);
        soc_step(*ctx);

        // Edge cleared.
        CHECK_FALSE(ctx->vars.target_stop_queued);
        CHECK(fx.timer.enqueued_events.empty());

        // Now charge again: cross threshold from below.
        ctx->vars.evse_dc_present_current_a = 125.0f;
        ctx->vars.battery_charge_wh = ctx->vars.battery_capacity_wh - 10.0f;
        ctx->vars.soc_pct = 99.983f;
        fx.timer.enqueued_events.clear();
        power_flowing(*ctx);

        soc_step(*ctx);

        CHECK(event_kind_enqueued(fx.timer.enqueued_events, module::EventKind::StopSession));
        CHECK(ctx->vars.target_stop_queued);
    }

    SECTION("stop_session: rising edge fires a second time after session-end reset") {
        // Latch must clear on session-end so a fresh session with SoC already
        // at threshold re-fires the StopSession edge. Without the reset, the
        // second session inherits target_stop_queued=true and the policy is inert until
        // SoC physically dips below threshold during the new session.
        TestFixture fx;
        fx.profile["dc"]["target_current_a"] = 125;
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.cfg.tick_interval_ms = 1000;
        fx.profile["behaviors"]["at_target"] = "stop";
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        // EvInfo passthrough delivers the full DC current this tick.
        ctx->vars.evse_dc_present_current_a = 125.0f;
        // Session 1: start just below capacity and cross the threshold.
        ctx->vars.battery_charge_wh = ctx->vars.battery_capacity_wh - 10.0f;
        ctx->vars.target_stop_queued = false;

        power_flowing(*ctx);
        soc_step(*ctx);

        REQUIRE(event_kind_enqueued(fx.timer.enqueued_events, module::EventKind::StopSession));
        REQUIRE(ctx->vars.target_stop_queued);

        // Session end: Unplugged::enter is the canonical reset path. After it
        // runs, target_stop_queued must be cleared so the rising edge can fire again.
        Unplugged unplugged{*ctx};
        unplugged.enter();
        REQUIRE_FALSE(ctx->vars.target_stop_queued);

        // Session 2: re-enter charging context, prime SoC just below capacity
        // again, clear the recorded events, and tick. The rising edge must
        // fire a second StopSession.
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ctx->vars.battery_charge_wh = ctx->vars.battery_capacity_wh - 10.0f;
        ctx->vars.soc_pct = 99.983f;
        fx.timer.enqueued_events.clear();
        power_flowing(*ctx);

        soc_step(*ctx);

        CHECK(event_kind_enqueued(fx.timer.enqueued_events, module::EventKind::StopSession));
        CHECK(ctx->vars.target_stop_queued);
    }
}

TEST_CASE("target_hook_samples_replacement_on_next_tick", "[evctl][profile]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->activate_car();
    ctx->vars.battery_charge_wh = ctx->vars.battery_capacity_wh;
    power_flowing(*ctx);
    soc_step(*ctx);
    REQUIRE(fx.timer.enqueued_events.empty());
    ctx->set_behaviors({{{"at_target", "stop"}}});
    REQUIRE(fx.timer.enqueued_events.empty());
    soc_step(*ctx);
    soc_step(*ctx);
    REQUIRE(fx.timer.enqueued_events.size() == 1);
    CHECK(kind_of(fx.timer.enqueued_events.front()) == module::EventKind::StopSession);
}

TEST_CASE("The battery tapers positive AC draw and idles at its target", "[evctl][taper]") {
    TestFixture fx;
    fx.profile["battery"]["initial_soc_pct"] = 90;
    auto ctx = fx.make_ctx();
    ensure_session(*ctx).selected = api::Selected{api::CarProtocol::IEC61851, api::CarService::AC, {}};
    ctx->vars.pwm_duty_cycle = 5;
    power_flowing(*ctx);
    soc_step(*ctx);
    CHECK_THAT(ctx->flowing_current_a(), Catch::Matchers::WithinAbs(9.6, 0.01));
    REQUIRE(ctx->vars.applied_ac_current_a);
    CHECK_THAT(*ctx->vars.applied_ac_current_a, Catch::Matchers::WithinAbs(9.6, 0.01));
    ctx->vars.battery_charge_wh = ctx->vars.battery_capacity_wh;
    soc_step(*ctx);
    CHECK(ctx->flowing_current_a() == 0);
    CHECK(ctx->vars.applied_ac_current_a == 0);
    CHECK(fx.timer.enqueued_events.empty());
}

TEST_CASE("BPT respects the discharge floor", "[evctl][discharge]") {
    TestFixture fx;
    fx.profile["battery"]["initial_soc_pct"] = 20.001;
    fx.cfg.tick_interval_ms = 1000;
    auto ctx = fx.make_ctx();
    ensure_session(*ctx).selected =
        api::Selected{api::CarProtocol::ISO15118_20, api::CarService::DC_BPT, api::CarPayment::EIM};
    ctx->vars.evse_dc_present_current_a = -80;
    power_flowing(*ctx);
    soc_step(*ctx);
    CHECK(ctx->vars.soc_pct == 20);
    soc_step(*ctx);
    CHECK(ctx->vars.soc_pct == 20);

    REQUIRE(fx.mocks.iso.last_discharge_current == 0);
    ctx->vars.evse_dc_present_current_a = 80;
    soc_step(*ctx);
    CHECK(fx.mocks.iso.last_discharge_current == ctx->car().dc.discharge_target_current_a);

    ensure_session(*ctx).selected->service = api::CarService::AC_BPT;
    ctx->vars.pwm_duty_cycle = 5;
    ctx->note_evse_ac_max_current(-10);
    ctx->vars.soc_pct = 21;
    REQUIRE(ctx->flowing_current_a() == -10);
    ctx->vars.soc_pct = 20;
    CHECK(ctx->flowing_current_a() == 0);
}

TEST_CASE("Legacy DC advertises the vehicle current limit independently of its target", "[evctl][dc-capability]") {
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_2", "DIN70121"};
    fx.profile["services"] = {"DC"};
    fx.profile["dc"]["target_current_a"] = 20;
    fx.profile["dc"]["max_current_a"] = 300;
    auto ctx = fx.make_ctx();
    ctx->select({GENERATE(api::CarProtocol::ISO15118_2, api::CarProtocol::DIN70121), api::CarService::DC,
                 api::CarPayment::EIM});
    ctx->vars.evse_dc_limits.update(0, 0);
    ctx->apply_battery_current();
    CHECK(ctx->vars.applied_dc_current == 20);
    CHECK(ctx->vars.applied_charge_limit == 300);
}

TEST_CASE("A resumed DC session receives its current limits again", "[evctl][taper-resume]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ensure_session(*ctx).selected =
        api::Selected{api::CarProtocol::ISO15118_2, api::CarService::DC, api::CarPayment::EIM};
    configure_mode(ctx->pending_car, api::ChargeMode::DcIso2);
    for (int session = 0; session < 2; ++session) {
        REQUIRE(ctx->iso_start_charging());
        fx.mocks.iso.clear();
        ctx->apply_battery_current();
        CHECK(contains_substr(fx.mocks.iso.records, "charge_current="));
        ctx->vars.iso_session_active = false;
    }
}

TEST_CASE("Small charge increments accumulate near a fractional target", "[evctl][fractional-target]") {
    TestFixture fx;
    fx.profile["battery"]["capacity_wh"] = 60001;
    fx.profile["battery"]["target_soc_pct"] = 55.2;
    fx.profile["battery"]["initial_soc_pct"] = 55.1999;
    fx.profile["behaviors"]["at_target"] = "stop";
    fx.cfg.tick_interval_ms = 100;
    auto ctx = fx.make_ctx();
    ensure_session(*ctx).selected = api::Selected{api::CarProtocol::IEC61851, api::CarService::AC, {}};
    ctx->vars.charging_current_a = 0.1;
    ctx->vars.pwm_duty_cycle = 5;
    ctx->vars.three_phases = false;
    power_flowing(*ctx);
    for (int tick = 0; tick < 150; ++tick)
        soc_step(*ctx);
    CHECK(ctx->vars.soc_pct == ctx->car().battery.target_soc_pct);
    CHECK(fx.timer.enqueued_events.size() == 1);
}

TEST_CASE("Open-loop DC energy follows the EVSE current and power ceilings", "[evctl][dc-power-cap]") {
    TestFixture fx;
    fx.profile["dc"]["target_current_a"] = 80;
    fx.cfg.tick_interval_ms = 1000;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::DcIso2);
    EvCtlRuntime::apply_passthrough_vars(*ctx, Event{DcEvseLimitsEvt{10, 1000}});
    const auto initial = ctx->vars.battery_charge_wh;
    power_flowing(*ctx);
    soc_step(*ctx);
    CHECK_THAT(ctx->vars.battery_charge_wh - initial, Catch::Matchers::WithinAbs(1000.0 / 3600, 0.001));
    EvCtlRuntime::apply_passthrough_vars(*ctx, Event{DcEvseLimitsEvt{10, 6000}});
    CHECK(ctx->flowing_current_a() == 10);
}

TEST_CASE("ev_info reports the targets the car requests while charging", "[evctl][ev_info]") {
    TestFixture fx;
    fx.profile["dc"]["target_current_a"] = 80;
    fx.profile["dc"]["target_voltage_v"] = 400;
    auto ctx = fx.make_ctx();
    const auto last_ev_info = [&fx] {
        return api::deserialize<api::EvInfo>(last_payload_for(fx.sink, fx.topics.everest_to_extern("ev_info")));
    };

    SECTION("DC reports the EVTargetCurrent under the EVSE limit and the EVTargetVoltage") {
        set_mode(*ctx, api::ChargeMode::DcIso2);
        Charging s{*ctx, Charging::Entry::CpClosed};
        s.enter();
        EvCtlRuntime::apply_passthrough_vars(*ctx, Event{DcEvseLimitsEvt{60, {}}});
        power_flowing(*ctx);
        soc_step(*ctx);
        CHECK(last_ev_info().target_current_a == 60);
        CHECK(last_ev_info().target_voltage_v == 400);
    }

    SECTION("DC caps the target at the EVSE power limit over the target voltage") {
        set_mode(*ctx, api::ChargeMode::DcIso2);
        Charging s{*ctx, Charging::Entry::CpClosed};
        s.enter();
        EvCtlRuntime::apply_passthrough_vars(*ctx, Event{DcEvseLimitsEvt{1000, 20000}});
        power_flowing(*ctx);
        soc_step(*ctx);
        CHECK(last_ev_info().target_current_a == 50);
        CHECK(last_ev_info().target_voltage_v == 400);
    }

    SECTION("ISO 15118-20 Dynamic DC reports the same limited target") {
        set_mode(*ctx, api::ChargeMode::DcIsoD20);
        Charging s{*ctx, Charging::Entry::CpClosed};
        s.enter();
        EvCtlRuntime::apply_passthrough_vars(*ctx, Event{DcEvseLimitsEvt{60, {}}});
        power_flowing(*ctx);
        soc_step(*ctx);
        CHECK(last_ev_info().target_current_a == 60);
        CHECK(last_ev_info().target_voltage_v == 400);
    }

    SECTION("DC BPT reports a discharge as negative current") {
        fx.profile["dc"]["discharge_target_current_a"] = 50;
        ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIsoD20);
        ensure_session(*ctx).selected->service = api::CarService::DC_BPT;
        Charging s{*ctx, Charging::Entry::CpClosed};
        s.enter();
        ctx->vars.evse_dc_present_current_a = -80;
        power_flowing(*ctx);
        soc_step(*ctx);
        CHECK(last_ev_info().power_flow == api::PowerFlow::Discharging);
        CHECK(last_ev_info().target_current_a == -50);
        CHECK(last_ev_info().target_voltage_v == 400);
    }

    SECTION("AC reports the per-phase current the car draws on the pilot's allowance and no voltage") {
        set_mode(*ctx, api::ChargeMode::AcIso2);
        Charging s{*ctx, Charging::Entry::CpClosed};
        s.enter();
        s.feed(Event{BspMeasurementPayload{25, {}, {}}});
        power_flowing(*ctx);
        soc_step(*ctx);
        CHECK_THAT(last_ev_info().target_current_a, Catch::Matchers::WithinAbs(15, 0.001));
        CHECK(last_ev_info().target_voltage_v == 0);
    }

    SECTION("AC BPT reports a discharge as negative current") {
        fx.profile["ac"]["max_discharge_power_w"] = 11040;
        ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIso2);
        ensure_session(*ctx).selected->service = api::CarService::AC_BPT;
        Charging s{*ctx, Charging::Entry::CpClosed};
        s.enter();
        s.feed(Event{BspMeasurementPayload{5, {}, {}}});
        ctx->note_evse_ac_max_current(-10);
        power_flowing(*ctx);
        soc_step(*ctx);
        CHECK(last_ev_info().target_current_a == -10);
        CHECK(last_ev_info().target_voltage_v == 0);
    }

    SECTION("DC idle at the target charge reports zero targets") {
        set_mode(*ctx, api::ChargeMode::DcIso2);
        Charging s{*ctx, Charging::Entry::CpClosed};
        s.enter();
        power_flowing(*ctx);
        soc_step(*ctx);
        REQUIRE(last_ev_info().target_current_a == 80);
        ctx->vars.battery_charge_wh = ctx->vars.battery_capacity_wh;
        soc_step(*ctx);
        CHECK(last_ev_info().target_current_a == 0);
        CHECK(last_ev_info().target_voltage_v == 0);
    }

    SECTION("Leaving the transfer reports zero targets at once") {
        set_mode(*ctx, api::ChargeMode::DcIso2);
        Charging s{*ctx, Charging::Entry::CpClosed};
        s.enter();
        power_flowing(*ctx);
        soc_step(*ctx);
        REQUIRE(last_ev_info().target_current_a == 80);
        REQUIRE(s.feed(Event{EventKind::PauseSession}).new_state);
        s.leave();
        CHECK(last_ev_info().target_current_a == 0);
        CHECK(last_ev_info().target_voltage_v == 0);
    }
}
