// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <iso15118/ev/d2/state/charge_parameter_discovery.hpp>

#include <iso15118/detail/helper.hpp>
#include <iso15118/ev/d2/state/cable_check.hpp>
#include <iso15118/ev/d2/state/power_delivery.hpp>
#include <iso15118/ev/detail/d2/context_helper.hpp>
#include <iso15118/ev/detail/d2/state/charge_parameter_discovery.hpp>
#include <iso15118/ev/detail/d2/state/state_helper.hpp>

namespace iso15118::ev::d2::state {

namespace charge_parameter_discovery {

using dt::from_physical_value;
using dt::to_physical_value;
using dt::Unit;

message_2::ChargeParameterDiscoveryRequest create_dc_request(dt::EnergyTransferMode mode,
                                                             const params::DcChargeParams& params,
                                                             const params::EnergyRequest& energy,
                                                             std::chrono::steady_clock::time_point now) {
    message_2::ChargeParameterDiscoveryRequest req;
    req.requested_energy_transfer_mode = mode;
    req.max_entries_sa_schedule_tuple = MAX_ENTRIES_SA_SCHEDULE_TUPLE;

    auto& dc = req.dc_ev_charge_parameter.emplace();
    // Table 99: EVReady TRUE means the EV is ready to charge, which it is not at parameter
    // discovery. PreCharge is where it flips, as in DIN.
    dc.dc_ev_status = make_dc_ev_status(params, false);
    dc.ev_maximum_current_limit = to_physical_value(params.max_charge_current, Unit::A);
    dc.ev_maximum_voltage_limit = to_physical_value(params.max_voltage, Unit::V);
    if (params.max_charge_power > 0.0f) {
        dc.ev_maximum_power_limit = to_physical_value(params.max_charge_power, Unit::W);
    }
    dc.ev_energy_capacity = to_physical_value(params.energy_capacity, Unit::Wh);
    if (const auto energy_wh = energy.stated_energy_wh()) {
        dc.ev_energy_request = to_physical_value(*energy_wh, Unit::Wh);
    }
    dc.departure_time = energy.departure_in(now);
    return req;
}

message_2::ChargeParameterDiscoveryRequest create_ac_request(dt::EnergyTransferMode mode,
                                                             const params::Iso2AcParams& params,
                                                             const params::EnergyRequest& energy,
                                                             std::chrono::steady_clock::time_point now) {
    message_2::ChargeParameterDiscoveryRequest req;
    req.requested_energy_transfer_mode = mode;
    req.max_entries_sa_schedule_tuple = MAX_ENTRIES_SA_SCHEDULE_TUPLE;

    auto& ac = req.ac_ev_charge_parameter.emplace();
    ac.departure_time = energy.departure_in(now);
    ac.e_amount = to_physical_value(energy.stated_energy_wh().value_or(params.e_amount), Unit::Wh);
    ac.ev_max_voltage = to_physical_value(params.ev_max_voltage, Unit::V);
    ac.ev_max_current = to_physical_value(params.ev_max_current, Unit::A);
    ac.ev_min_current = to_physical_value(params.ev_min_current, Unit::A);
    return req;
}

Result handle_response(const message_2::ChargeParameterDiscoveryResponse& res) {
    Result result;
    // The response code is validated by expect_response; only EVSEProcessing and the offer decide here.
    result.valid = true;
    result.finished = (res.evse_processing == dt::EVSEProcessing::Finished);

    if (res.sa_schedule_list.has_value() and not res.sa_schedule_list->empty()) {
        const auto& tuple = res.sa_schedule_list->front();
        result.sa_schedule_tuple_id = tuple.sa_schedule_tuple_id;
        result.selected_pmax_schedule = tuple.pmax_schedule;
    } else if (result.finished) {
        // [V2G2-286]/[V2G2-773]: the following PowerDeliveryReq must reference a SAScheduleTupleID from
        // this response. A Finished response without a usable SAScheduleList leaves no legal way on.
        result.valid = false;
    }

    if (res.dc_evse_charge_parameter.has_value()) {
        const auto& dc = res.dc_evse_charge_parameter.value();
        iso15118::session::feedback::DcMaximumLimits limits;
        limits.voltage = static_cast<float>(from_physical_value(dc.evse_maximum_voltage_limit));
        limits.current = static_cast<float>(from_physical_value(dc.evse_maximum_current_limit));
        limits.power = static_cast<float>(from_physical_value(dc.evse_maximum_power_limit));
        result.dc_limits = limits;
    }

    if (res.ac_evse_charge_parameter.has_value()) {
        result.ac_nominal_voltage = res.ac_evse_charge_parameter->evse_nominal_voltage;
        result.ac_evse_max_current = res.ac_evse_charge_parameter->evse_max_current;
    }

    return result;
}

} // namespace charge_parameter_discovery

namespace {

void send_request(Context& ctx) {
    const auto mode = ctx.params().energy_transfer_mode;
    const auto& energy = ctx.params().energy_request;
    const auto now = std::chrono::steady_clock::now();
    ctx.send_request(is_dc_mode(mode)
                         ? charge_parameter_discovery::create_dc_request(mode, ctx.get_dc_params(), energy, now)
                         : charge_parameter_discovery::create_ac_request(mode, ctx.params().ac, energy, now));
}

} // namespace

BasePointerType to_charge_parameter_discovery(Context& ctx) {
    send_request(ctx);
    return ctx.create_state<ChargeParameterDiscovery>();
}

void ChargeParameterDiscovery::enter() {
    logf_debug("Enter state: ChargeParameterDiscovery (ISO 15118-2)");
}

Result ChargeParameterDiscovery::feed(Event ev) {
    if (m_waiting_power) {
        if (ev != Event::CONTROL_MESSAGE)
            return Result::ignored();
        if (auto stop = stop_through_power_delivery<PowerDelivery::StopBeforeStart>(m_ctx, false))
            return std::move(*stop);
        if (m_ctx.ac_power_permitted())
            return to_power_delivery(m_ctx, PowerDelivery::Start{});
        return Result::ignored();
    }
    if (ev != Event::V2GTP_MESSAGE) {
        return Result::ignored();
    }

    const auto variant = m_ctx.pull_response();
    const auto* res = expect_response<message_2::ChargeParameterDiscoveryResponse>(m_ctx, *variant);
    if (res == nullptr) {
        return Result::stopping();
    }

    const bool is_dc = is_dc_mode(m_ctx.params().energy_transfer_mode);
    bool charger_requests_stop = false;
    if (is_dc) {
        if (res->dc_evse_charge_parameter.has_value()) {
            charger_requests_stop = evse_requests_stop(res->dc_evse_charge_parameter->dc_evse_status);
        }
    } else if (res->ac_evse_charge_parameter.has_value()) {
        charger_requests_stop =
            res->ac_evse_charge_parameter->ac_evse_status.notification == dt::EVSENotification::StopCharging;
    }

    const auto result = charge_parameter_discovery::handle_response(*res);
    if (result.sa_schedule_tuple_id.has_value()) {
        m_ctx.set_sa_schedule_tuple_id(result.sa_schedule_tuple_id.value());
    }

    if (not is_dc and result.finished and result.valid) {
        if (auto stop = stop_through_power_delivery<PowerDelivery::StopBeforeStart>(m_ctx, charger_requests_stop)) {
            return std::move(*stop);
        }
    }
    if (auto stop = charger_stop_before_start(m_ctx, charger_requests_stop)) {
        return std::move(*stop);
    }
    if (auto stop = stop_before_start(m_ctx)) {
        return std::move(*stop);
    }

    if (not result.finished) {
        send_request(m_ctx);
        return Result::awaiting();
    }

    if (not result.valid) {
        logf_error("ChargeParameterDiscoveryRes is Finished without a usable SAScheduleList; stopping the session");
        m_ctx.stop_session();
        return Result::stopping();
    }

    m_ctx.evse_info.selected_pmax_schedule = result.selected_pmax_schedule;

    if (is_dc and result.dc_limits.has_value()) {
        report_dc_limits(m_ctx, result.dc_limits.value());
    }
    if (result.ac_nominal_voltage.has_value()) {
        m_ctx.evse_info.ac_nominal_voltage = result.ac_nominal_voltage;
    }
    if (not is_dc and result.ac_evse_max_current.has_value()) {
        m_ctx.feedback.ac_evse_max_current(static_cast<float>(from_physical_value(result.ac_evse_max_current.value())));
    }

    m_ctx.feedback.ev_power_ready();
    if (is_dc) {
        return CableCheck::begin(m_ctx);
    }
    if (!m_ctx.ac_power_permitted())
        return Result::waiting(m_ctx.create_state<ChargeParameterDiscovery>(true));
    return to_power_delivery(m_ctx, PowerDelivery::Start{});
}

} // namespace iso15118::ev::d2::state
