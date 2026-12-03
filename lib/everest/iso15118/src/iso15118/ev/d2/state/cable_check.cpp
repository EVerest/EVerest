// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <iso15118/ev/d2/state/cable_check.hpp>

#include <iso15118/detail/helper.hpp>
#include <iso15118/ev/d2/state/pre_charge.hpp>
#include <iso15118/ev/detail/d2/context_helper.hpp>
#include <iso15118/ev/detail/d2/state/cable_check.hpp>
#include <iso15118/ev/detail/d2/state/pre_charge.hpp>
#include <iso15118/ev/detail/d2/state/state_helper.hpp>

namespace iso15118::ev::d2::state {

namespace cable_check {

message_2::CableCheckRequest create_request(const dt::DC_EVStatus& dc_ev_status) {
    message_2::CableCheckRequest req;
    req.dc_ev_status = dc_ev_status;
    return req;
}

Result handle_response(const message_2::CableCheckResponse& res) {
    Result result;
    result.finished = (res.evse_processing == dt::EVSEProcessing::Finished);
    if (not result.finished) {
        return result;
    }
    const auto status = res.dc_evse_status.status_code;
    result.evse_shutdown =
        (status == dt::DC_EVSEStatusCode::EVSE_Shutdown or status == dt::DC_EVSEStatusCode::EVSE_EmergencyShutdown);
    // Valid and Warning are accepted; Invalid, Fault, No_IMD and an absent element are not.
    result.isolation_ok = res.dc_evse_status.isolation_status.has_value() and
                          (res.dc_evse_status.isolation_status.value() == dt::IsolationLevel::Valid or
                           res.dc_evse_status.isolation_status.value() == dt::IsolationLevel::Warning);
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
    logf_debug("Enter state: CableCheck (ISO 15118-2)");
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

    const auto* res = expect_response<message_2::CableCheckResponse>(m_ctx, *variant);
    if (res == nullptr) {
        return Result::stopping();
    }

    // The answer is to a request sent before the fault latched: report it in the next request.
    if (holds_stop_for_lock_fault(m_ctx)) {
        lock_fault_sent = send(m_ctx);
        return Result::awaiting();
    }

    const auto result = cable_check::handle_response(*res);

    if (not result.finished) {
        lock_fault_sent = send(m_ctx);
        return Result::awaiting();
    }

    if (result.evse_shutdown) {
        logf_error("CableCheck finished with the EVSE shutting down; stopping the session");
        m_ctx.stop_session();
        return Result::stopping();
    }

    if (not result.isolation_ok) {
        logf_error("CableCheck finished without a valid isolation result; stopping the session");
        m_ctx.stop_session();
        return Result::stopping();
    }

    m_ctx.end_lock_fault_hold();
    if (auto stop = stop_before_start(m_ctx)) {
        return std::move(*stop);
    }
    const auto params = m_ctx.get_dc_params();
    m_ctx.send_request(pre_charge::create_request(make_dc_ev_status(params, true), params.target_voltage));
    return m_ctx.create_state<PreCharge>();
}

} // namespace iso15118::ev::d2::state
