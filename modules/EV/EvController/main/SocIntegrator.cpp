// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "SocIntegrator.hpp"

#include "Events.hpp"
#include "FsmContext.hpp"

#include <algorithm>

namespace module {

namespace {

// Milliseconds to hours, so power [W] * factor [h] is energy in [Wh].
// Must match EvManager's MS_FACTOR in car_simulation.cpp.
constexpr double MS_FACTOR = (1.0 / 60.0 / 60.0 / 1000.0);

namespace api = everest::lib::API::V1_0::types::ev_controller;

double instantaneous_power_w(const FsmContext& ctx) {
    const double current = ctx.flowing_current_a();
    if (ctx.vars.ac_transfer())
        return current * ctx.car().ac.nominal_voltage * (ctx.vars.three_phases ? 3 : 1);
    return current * ctx.vars.dc_present_voltage_v;
}

bool integrate_soc(FsmContext& ctx, double power) {
    if (ctx.vars.battery_capacity_wh <= 0)
        return false;
    const double capacity = ctx.vars.battery_capacity_wh;
    const double before = ctx.vars.battery_charge_wh;
    double low = 0;
    double high = capacity;
    if (power > 0) {
        high = std::min(capacity, std::max(before, capacity * ctx.car().battery.target_soc_pct / 100));
    } else if (power < 0 && ctx.vars.bpt_transfer()) {
        low = std::max(0.0, std::min(before, capacity * ctx.car().battery.discharge_min_soc_pct / 100));
    }
    ctx.vars.battery_charge_wh = std::clamp(before + power * MS_FACTOR * ctx.cfg.tick_interval_ms, low, high);
    ctx.vars.soc_pct = static_cast<float>(100 * ctx.vars.battery_charge_wh / capacity);
    return true;
}

} // namespace

void soc_step(FsmContext& ctx) {
    ctx.update_power_flow();
    const double power = instantaneous_power_w(ctx);
    if (!ctx.external_soc && !integrate_soc(ctx, power))
        return;
    ctx.apply_battery_current();
    const double threshold = ctx.car().battery.target_soc_pct;
    const bool stop = ctx.vars.soc_pct >= threshold &&
                      sample_behavior<BehaviorHook::BatteryTarget>(ctx.behaviors()) == api::AtTarget::Stop;
    if (stop && !ctx.vars.target_stop_queued) {
        ctx.enqueue(Event{StopSessionCmd{}});
    }
    ctx.vars.target_stop_queued = stop;

    ctx.publish_e2m_ev_info();
    ctx.publish_internal_ev_info();
    ctx.iso_update_soc(ctx.vars.soc_pct);
    // Omitting a measurement for the entire session puts zero on the wire.
    ctx.iso_report_present_values(static_cast<float>(power));
}

} // namespace module
