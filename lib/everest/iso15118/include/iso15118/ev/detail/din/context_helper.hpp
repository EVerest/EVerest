// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <optional>
#include <utility>

#include <iso15118/detail/helper.hpp>
#include <iso15118/ev/detail/context_helper.hpp>
#include <iso15118/ev/din/context.hpp>
#include <iso15118/ev/din/state/session_stop.hpp>
#include <iso15118/ev/message_din/response_variant.hpp>
#include <iso15118/ev/session/stop_reason.hpp>
#include <iso15118/message_din/common_types.hpp>

namespace iso15118::ev::din {

// Validate a response: expected variant, session id of the active session, response code below FAILED.
// On failure, logs it unless the decoder already did, stops the session and returns nullptr; the
// caller then returns Result::stopping().
template <typename Res> const Res* expect_response(Context& ctx, const message_din::ResponseVariant& variant) {
    const auto* res = expect_response_type<Res>(ctx, variant);
    if (res == nullptr) {
        return nullptr;
    }
    if (res->header.session_id != ctx.get_session_id()) {
        logf_error("Response session_id does not match the active session");
        ctx.stop_session();
        return nullptr;
    }
    if (res->response_code >= message_din::datatypes::ResponseCode::FAILED) {
        if (res->response_code <= message_din::datatypes::ResponseCode::FAILED_WrongEnergyTransferType)
            ctx.feedback.session_stop_acknowledged();
        logf_error("Response rejected with response_code: %d", static_cast<int>(res->response_code));
        ctx.stop_session();
        return nullptr;
    }
    return res;
}

// EvSessionParams::test_lock_fault_in_cable_check: before and during CableCheck, hold an EV stop until a
// CableCheckRes answers a CableCheckReq that carried the connector lock fault. An answer to a request sent before
// the fault does not count. The hold ends when CableCheck finishes.
inline bool holds_stop_for_lock_fault(const Context& ctx) {
    return ctx.params().test_lock_fault_in_cable_check and ctx.get_dc_params().connector_lock_fault and
           not ctx.lock_fault_hold_ended();
}

// [V2G-DC-650]: EVSE_Shutdown stops charging; [V2G-DC-893] and [V2G-DC-899] also exempt EVSE_EmergencyShutdown
// from the codes the EVCC disregards. [V2G-DC-637]: other status codes are informational;
// EVSE_IsolationMonitoringActive and EVSE_Malfunction stay set in real SECCs.
// StopCharging is no DC stop signal ([V2G-DC-500] keeps EVSENotification at None), but SECCs send it alone for a
// no-energy stop (#3609), so it is honored.
inline bool evse_requests_stop(const message_din::datatypes::DcEvseStatus& status) {
    namespace dt = message_din::datatypes;
    if (status.evse_notification == dt::EvseNotification::StopCharging) {
        return true;
    }
    return status.evse_status_code == dt::DcEvseStatusCode::EVSE_Shutdown or
           status.evse_status_code == dt::DcEvseStatusCode::EVSE_EmergencyShutdown;
}

// Before PowerDelivery(Start): an EV stop or pause goes straight to SessionStop.
inline std::optional<Result> stop_before_start(Context& ctx) {
    if (holds_stop_for_lock_fault(ctx)) {
        return std::nullopt;
    }
    if (const auto reason = session::requested_by_ev(ctx)) {
        if (ctx.has_request())
            ctx.discard_request();
        return Result{state::to_session_stop(ctx, *reason)};
    }
    return std::nullopt;
}

// As above, and an EVSE stop terminates the session, even over an EV pause or a lock fault hold.
// SessionStopReq is in sequence after ChargeParameterDiscoveryRes [V2G-DC-965]/[V2G-DC-966], CableCheckRes
// [V2G-DC-455]/[V2G-DC-499] and PreChargeRes [V2G-DC-458].
inline std::optional<Result> stop_before_start(Context& ctx, const char* state_name,
                                               const message_din::datatypes::DcEvseStatus& status) {
    namespace dt = message_din::datatypes;
    if (evse_requests_stop(status)) {
        const auto code = status.evse_status_code;
        const auto level =
            code == dt::DcEvseStatusCode::EVSE_Shutdown or code == dt::DcEvseStatusCode::EVSE_EmergencyShutdown
                ? LogLevel::Error
                : LogLevel::Warning;
        logf(level, "%s: SECC requested a stop (EVSEStatusCode %d, EVSENotification %d), transitioning to SessionStop",
             state_name, static_cast<int>(status.evse_status_code), static_cast<int>(status.evse_notification));
        ctx.feedback.stop_from_charger();
        return Result{state::to_session_stop(ctx, session::StopReason::EvseTerminate)};
    }
    return stop_before_start(ctx);
}

} // namespace iso15118::ev::din
