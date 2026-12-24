// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <optional>
#include <utility>

#include <iso15118/detail/helper.hpp>
#include <iso15118/ev/d2/context.hpp>
#include <iso15118/ev/d2/state/power_delivery.hpp>
#include <iso15118/ev/d2/state/session_stop.hpp>
#include <iso15118/ev/detail/context_helper.hpp>
#include <iso15118/ev/message_2/response_variant.hpp>
#include <iso15118/ev/session/stop_reason.hpp>
#include <iso15118/message_2/common_types.hpp>

namespace iso15118::ev::d2 {

// Validate a response: expected variant, session id of the active session, response code below FAILED.
// On failure, logs it unless the decoder already did, stops the session and returns nullptr; the
// caller then returns Result::stopping().
template <typename Res> const Res* expect_response(Context& ctx, const message_2::ResponseVariant& variant) {
    const auto* res = expect_response_type<Res>(ctx, variant);
    if (res == nullptr) {
        return nullptr;
    }
    if (res->header.session_id != ctx.get_session_id()) {
        logf_error("Response session_id does not match the active session");
        ctx.stop_session();
        return nullptr;
    }
    if (res->response_code >= message_2::datatypes::ResponseCode::FAILED) {
        if (res->response_code <= message_2::datatypes::ResponseCode::FAILED_CertificateRevoked)
            ctx.feedback.session_stop_acknowledged();
        logf_error("Response rejected with response_code: %d", static_cast<int>(res->response_code));
        ctx.stop_session();
        return nullptr;
    }
    return res;
}

inline bool is_dc_mode(message_2::datatypes::EnergyTransferMode mode) {
    using message_2::datatypes::EnergyTransferMode;
    return mode == EnergyTransferMode::DC_core or mode == EnergyTransferMode::DC_extended or
           mode == EnergyTransferMode::DC_combo_core or mode == EnergyTransferMode::DC_unique;
}

// EvSessionParams::test_lock_fault_in_cable_check: before and during CableCheck, hold an EV stop until a
// CableCheckRes answers a CableCheckReq that carried the connector lock fault. An answer to a request sent before
// the fault does not count. The hold ends when CableCheck finishes.
inline bool holds_stop_for_lock_fault(const Context& ctx) {
    return ctx.params().test_lock_fault_in_cable_check and ctx.get_dc_params().connector_lock_fault and
           is_dc_mode(ctx.params().energy_transfer_mode) and not ctx.lock_fault_hold_ended();
}

// [V2G2-538]: before PowerDeliveryReq(Start) the SECC takes only the next request in sequence, so a stop
// sends nothing and ends the session with an error, closing the connection [V2G2-728] [V2G2-025].
inline Result error_stop(Context& ctx, session::StopReason reason) {
    if (ctx.has_request()) {
        ctx.discard_request();
    }
    if (session::is_pause(reason)) {
        ctx.pause_session();
    } else {
        ctx.stop_session();
    }
    return Result::stopping();
}

// Before PreCharge, or in AC ChargeParameterDiscovery without a PowerDelivery exit: an EV stop or pause is an error
// stop.
inline std::optional<Result> stop_before_start(Context& ctx) {
    if (holds_stop_for_lock_fault(ctx)) {
        return std::nullopt;
    }
    if (const auto reason = session::requested_by_ev(ctx)) {
        return error_stop(ctx, *reason);
    }
    return std::nullopt;
}

// [V2G2-359]/[V2G2-365] (Tables 93/96), [V2G2-679]: honor StopCharging within NotificationMaxDelay.
inline std::optional<session::StopReason> charger_stop(Context& ctx, bool requested) {
    if (not requested) {
        return std::nullopt;
    }
    ctx.feedback.stop_from_charger();
    return session::StopReason::EvseTerminate;
}

// The DC EVSE asks to stop: StopCharging, or a shutdown status code whatever the notification says.
inline bool evse_requests_stop(const message_2::datatypes::DC_EVSEStatus& status) {
    namespace dt = message_2::datatypes;
    return status.notification == dt::EVSENotification::StopCharging or
           status.status_code == dt::DC_EVSEStatusCode::EVSE_Shutdown or
           status.status_code == dt::DC_EVSEStatusCode::EVSE_EmergencyShutdown;
}

// ChargeParameterDiscovery and CableCheck: the charger's stop is an error stop.
inline std::optional<Result> charger_stop_before_start(Context& ctx, bool requested) {
    if (const auto reason = charger_stop(ctx, requested)) {
        return error_stop(ctx, *reason);
    }
    return std::nullopt;
}

// [V2G2-587] [V2G2-573]: from PreChargeRes, or a Finished AC ChargeParameterDiscoveryRes, until
// PowerDeliveryReq(Start) is sent, the SECC takes PowerDeliveryReq, so a stop is a PowerDelivery StopPhase.
// The charger's stop wins over the EV's.
template <typename StopPhase>
std::optional<Result> stop_through_power_delivery(Context& ctx, bool charger_requests_stop) {
    auto reason = charger_stop(ctx, charger_requests_stop);
    if (not reason) {
        reason = session::requested_by_ev(ctx);
    }
    if (not reason) {
        return std::nullopt;
    }
    if (ctx.has_request()) {
        ctx.discard_request();
    }
    return Result{state::to_power_delivery(ctx, StopPhase{*reason})};
}

} // namespace iso15118::ev::d2
