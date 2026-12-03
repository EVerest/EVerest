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

Result handle_response(const message_din::CableCheckResponse& res) {
    Result result;
    result.finished = (res.evse_processing == dt::EvseProcessing::Finished);

    const auto status = res.dc_evse_status.evse_status_code;
    result.evse_shutdown =
        (status == dt::DcEvseStatusCode::EVSE_Shutdown or status == dt::DcEvseStatusCode::EVSE_EmergencyShutdown);
    return result;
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

    // [V2G-DC-899]: an EVSE shutdown ends CableCheck, also while the lock fault holds the EV stop.
    const auto result = cable_check::handle_response(*res);
    if (result.evse_shutdown) {
        logf_error("CableCheck finished with an EVSE (emergency) shutdown, stopping the session");
        return to_session_stop(m_ctx, session::StopReason::EvseTerminate);
    }

    // The answer is to a request sent before the fault latched: report it in the next request.
    if (holds_stop_for_lock_fault(m_ctx)) {
        lock_fault_sent = send(m_ctx);
        return Result::awaiting();
    }

    // [V2G-DC-880] [V2G-DC-886]: an Ongoing answer keeps the isolation test running, so a reported lock fault is
    // sent again until the SECC ends the session or finishes the test.
    if (not result.finished and m_ctx.lock_fault_hold_ended() and m_ctx.get_dc_params().connector_lock_fault) {
        lock_fault_sent = send(m_ctx);
        return Result::awaiting();
    }

    if (result.finished) {
        m_ctx.end_lock_fault_hold();
    }
    if (auto stop = stop_before_start(m_ctx)) {
        return std::move(*stop);
    }

    if (result.finished) {
        return to_pre_charge(m_ctx);
    }

    // EVSEProcessing::Ongoing: re-poll. The session owns the ongoing guard.
    lock_fault_sent = send(m_ctx);
    return Result::awaiting();
}

} // namespace iso15118::ev::din::state
