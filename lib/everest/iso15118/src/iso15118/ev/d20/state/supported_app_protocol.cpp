// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <iso15118/ev/d20/state/supported_app_protocol.hpp>

#include <algorithm>

#include <iso15118/ev/d20/state/session_setup.hpp>

#include <iso15118/message/supported_app_protocol.hpp>

#include <iso15118/detail/helper.hpp>
#include <iso15118/ev/detail/d20/context_helper.hpp>

namespace iso15118::ev::d20::state {

using ResponseCode = message_20::SupportedAppProtocolResponse::ResponseCode;

message_20::SupportedAppProtocolRequest
SupportedAppProtocol::make_request(const std::vector<message_20::SupportedAppProtocol>& advertised) {
    message_20::SupportedAppProtocolRequest req{};
    // The request carries a fixed_vector, which throws once it is full.
    const auto count = std::min(advertised.size(), req.app_protocol.max_size());
    for (std::size_t i = 0; i < count; ++i) {
        req.app_protocol.push_back(advertised[i]);
    }
    return req;
}

void SupportedAppProtocol::enter() {
    logf_debug("Enter state: SupportedAppProtocol");
}

Result SupportedAppProtocol::feed(Event ev) {
    if (ev != Event::V2GTP_MESSAGE) {
        return Result::ignored();
    }

    auto variant = m_ctx.pull_response();

    const auto* res = expect_response_type<message_20::SupportedAppProtocolResponse>(m_ctx, *variant);
    if (res == nullptr) {
        m_ctx.feedback.invalid_sap();
        return Result::stopping();
    }

    if (res->response_code != ResponseCode::OK_SuccessfulNegotiation and
        res->response_code != ResponseCode::OK_SuccessfulNegotiationWithMinorDeviation) {
        if (res->response_code == ResponseCode::Failed_NoNegotiation) {
            m_ctx.feedback.no_match({config::Mismatch::NoCommonProtocol, std::nullopt});
        } else {
            m_ctx.feedback.invalid_sap();
        }
        logf_error("SupportedAppProtocol negotiation failed with response code: %d",
                   static_cast<int>(res->response_code));
        m_ctx.stop_session();
        return Result::stopping();
    }

    const auto match =
        res->schema_id ? session::resolve_schema_id(m_ctx.options().offered_protocols, *res->schema_id) : std::nullopt;
    if (!match) {
        m_ctx.feedback.invalid_sap();
        logf_error("SupportedAppProtocolRes accepted negotiation without a matching schema ID");
        m_ctx.stop_session();
        return Result::stopping();
    }
    if (!match->services.empty()) {
        m_ctx.set_services(match->services);
    }
    const auto protocol = match->protocol;
    m_ctx.accept_protocol(protocol, match->entry);
    m_ctx.feedback.selected_protocol(protocol);

    if (protocol != ProtocolId::ISO15118_20) {
        return Result::handover();
    }

    // Re-joining a paused session: its id goes into the header, otherwise all zeros.
    if (const auto& resume = m_ctx.options().resume) {
        m_ctx.get_session().set_id(resume->session_id);
    }
    m_ctx.send_request(SessionSetup::make_request(m_ctx.get_evcc_id()));
    return m_ctx.create_state<SessionSetup>();
}

} // namespace iso15118::ev::d20::state
