// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH, Roger Bedell, and Contributors to EVerest
#include <algorithm>

#include <iso15118/detail/helper.hpp>
#include <iso15118/ev/d20/context.hpp>
#include <iso15118/ev/d20/state/authorization_setup.hpp>
#include <iso15118/ev/d20/state/service_selection.hpp>
#include <iso15118/ev/d20/state/session_setup.hpp>
#include <iso15118/ev/detail/d20/context_helper.hpp>
#include <iso15118/message/session_setup.hpp>

namespace iso15118::ev::d20::state {

namespace {

bool session_is_zero(const message_20::datatypes::SessionId& session_id) {
    return std::all_of(session_id.begin(), session_id.end(), [](int i) { return i == 0; });
}

void accept_session(Context& ctx, const message_20::SessionSetupResponse& res) {
    ctx.secc_clock().synchronize(res.header.timestamp);
    ctx.feedback.evse_id(res.evseid);
}

} // namespace

message_20::SessionSetupRequest SessionSetup::make_request(const message_20::datatypes::Identifier& evcc_id) {
    message_20::SessionSetupRequest req{};
    req.evccid = evcc_id;
    return req;
}

void SessionSetup::enter() {
    logf_debug("Enter state: SessionSetup");
}

Result SessionSetup::feed(Event ev) {
    if (ev != Event::V2GTP_MESSAGE) {
        return Result::ignored();
    }

    const auto variant = m_ctx.pull_response();

    // SessionSetup establishes the session id (it arrives IN the response), so the
    // generic session-id check does not apply; validate the returned id here instead.
    const auto* res = expect_response_type<message_20::SessionSetupResponse>(m_ctx, *variant);
    if (res == nullptr) {
        return Result::stopping();
    }

    using message_20::datatypes::ResponseCode;

    const auto& resume = m_ctx.options().resume;
    const bool resuming = resume.has_value();

    // OK_OldSessionJoined is only valid when this EV asked to resume.
    if (res->response_code == ResponseCode::OK_OldSessionJoined and not resuming) {
        logf_error("EVSE joined an old session although this EV requested a new one; aborting");
        m_ctx.stop_session();
        return Result::stopping();
    }

    // Strict on purpose: this EV exists to surface SECC deviations, so plain OK and every
    // WARNING_* are rejected here even though the generic table accepts them elsewhere.
    if (res->response_code != ResponseCode::OK_NewSessionEstablished and
        res->response_code != ResponseCode::OK_OldSessionJoined) {
        logf_error("SessionSetupResponse rejected with response_code %d: a new session requires "
                   "OK_NewSessionEstablished",
                   static_cast<int>(res->response_code));
        m_ctx.stop_session();
        return Result::stopping();
    }

    if (res->evseid.empty()) {
        logf_error("EVSEID is empty. Abort the session.");
        m_ctx.stop_session();
        return Result::stopping();
    }

    if (res->response_code == ResponseCode::OK_OldSessionJoined) {
        logf_info("Paused session re-joined by EVSE.");
        if (res->header.session_id != m_ctx.get_session().get_id()) {
            logf_error("OK_OldSessionJoined with a different session id. Abort the session.");
            m_ctx.stop_session();
            return Result::stopping();
        }
        const auto& retained = resume->selected_service;
        if (not retained.has_value()) {
            logf_error("OK_OldSessionJoined, but the paused session selected no service to continue. Abort the "
                       "session.");
            m_ctx.stop_session();
            return Result::stopping();
        }
        // The SECC checks the retained selection, so it wins over the service this start was configured for.
        if (retained->service != m_ctx.selected_service()) {
            logf_warning("Re-joined session continues the retained service %d instead of the configured service %d",
                         static_cast<int>(retained->service), static_cast<int>(m_ctx.selected_service()));
        }
        m_ctx.restore_service_selection(*retained);
        m_ctx.feedback.selected(resume->selection.value_or(
            config::Selection{ProtocolId::ISO15118_20, retained->service, config::Payment::ExternalPayment}));
        accept_session(m_ctx, *res);
        // The SECC continues the retained selection with ChargeParameterDiscovery.
        return to_charge_parameter_discovery(m_ctx);
    }

    logf_info("New session established by EVSE.");

    if (session_is_zero(res->header.session_id)) {
        logf_error("Returned SessionID is zero although a new session was requested. Abort the session.");
        m_ctx.stop_session();
        return Result::stopping();
    }

    m_ctx.get_session().set_id(res->header.session_id);
    accept_session(m_ctx, *res);
    m_ctx.send_request(AuthorizationSetup::make_request());
    return {m_ctx.create_state<AuthorizationSetup>()};
}

} // namespace iso15118::ev::d20::state
