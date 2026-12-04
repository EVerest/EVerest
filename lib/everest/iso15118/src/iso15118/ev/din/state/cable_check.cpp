// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <iso15118/ev/din/state/cable_check.hpp>

#include <iso15118/detail/helper.hpp>
#include <iso15118/ev/detail/din/context_helper.hpp>
#include <iso15118/ev/detail/din/state/cable_check.hpp>
#include <iso15118/ev/detail/din/state/state_helper.hpp>
#include <iso15118/ev/din/state/pre_charge.hpp>

namespace iso15118::ev::din::state {

namespace cable_check {

message_din::CableCheckRequest create_request(const dt::DcEvStatus& dc_ev_status) {
    message_din::CableCheckRequest req;
    req.dc_ev_status = dc_ev_status;
    return req;
}

} // namespace cable_check

namespace {

// Returns whether the request carries the connector lock fault.
bool send(Context& ctx) {
    const auto params = ctx.get_dc_params();
    ctx.send_request(cable_check::create_request(make_dc_ev_status(params, not params.connector_lock_fault)));
    return params.connector_lock_fault;
}

} // namespace

Result CableCheck::begin(Context& ctx) {
    // Without CP-state feedback there is nothing to wait for.
    if (ctx.has_cp_state_feedback() and not ctx.cp_state_c_or_d() and not holds_stop_for_lock_fault(ctx)) {
        return Result::waiting(ctx.create_state<CableCheck>(Entry{false}));
    }
    return ctx.create_state<CableCheck>(Entry{true, send(ctx)});
}

void CableCheck::enter() {
    logf_debug("Enter state: CableCheck (DIN 70121)");
    // The Session's ongoing guard bounds the wait for CP state C or D.
    if (not request_sent) {
        logf_debug("CableCheck holds the first request until CP state C or D");
    }
}

Result CableCheck::feed(Event ev) {
    if (ev == Event::CONTROL_MESSAGE) {
        if (request_sent and not m_ctx.has_request()) {
            return Result::ignored();
        }
        if (auto stop = stop_before_start(m_ctx)) {
            return std::move(*stop);
        }
        if (request_sent or (not m_ctx.cp_state_c_or_d() and not holds_stop_for_lock_fault(m_ctx))) {
            return Result::ignored();
        }
        lock_fault_sent = send(m_ctx);
        request_sent = true;
        return Result::awaiting();
    }

    if (ev != Event::V2GTP_MESSAGE) {
        return Result::ignored();
    }

    const auto variant = m_ctx.pull_response();

    if (not request_sent) {
        logf_error("CableCheck received a response before sending its request; stopping the session");
        m_ctx.stop_session();
        return Result::stopping();
    }
    if (lock_fault_sent) {
        m_ctx.end_lock_fault_hold();
    }

    const auto* res = expect_response<message_din::CableCheckResponse>(m_ctx, *variant);
    if (res == nullptr) {
        return Result::stopping();
    }

    const bool finished = res->evse_processing == dt::EvseProcessing::Finished;

    // [V2G-DC-886] [V2G-DC-898]: an Ongoing answer keeps the isolation test running, so a reported lock fault is
    // sent again until the SECC ends the session or finishes the test.
    if (not finished and m_ctx.lock_fault_hold_ended() and m_ctx.get_dc_params().connector_lock_fault and
        not evse_requests_stop(res->dc_evse_status)) {
        lock_fault_sent = send(m_ctx);
        return Result::awaiting();
    }

    if (finished) {
        m_ctx.end_lock_fault_hold();
    }
    // Checked in any EVSEProcessing state. [V2G-DC-893/894]: once EVSEProcessing is Finished the EVCC
    // disregards EVSEIsolationStatus and every EVSEStatusCode except EVSE_Shutdown and
    // EVSE_EmergencyShutdown before sending PreChargeReq. [V2G-DC-899]: an EVSE stop ends CableCheck, also
    // while the lock fault holds the EV stop.
    if (auto stop = stop_before_start(m_ctx, "CableCheck", res->dc_evse_status)) {
        return std::move(*stop);
    }

    if (finished) {
        return to_pre_charge(m_ctx);
    }

    // EVSEProcessing::Ongoing: re-poll. The session owns the ongoing guard.
    lock_fault_sent = send(m_ctx);
    return Result::awaiting();
}

} // namespace iso15118::ev::din::state
