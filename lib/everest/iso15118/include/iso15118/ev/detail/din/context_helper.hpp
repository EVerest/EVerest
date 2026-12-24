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

} // namespace iso15118::ev::din
