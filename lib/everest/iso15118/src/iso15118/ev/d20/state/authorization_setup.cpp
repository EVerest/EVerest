// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH, Roger Bedell and Contributors to EVerest
#include <algorithm>
#include <utility>

#include <iso15118/detail/helper.hpp>
#include <iso15118/ev/d20/context.hpp>
#include <iso15118/ev/d20/state/authorization.hpp>
#include <iso15118/ev/d20/state/authorization_setup.hpp>
#include <iso15118/ev/d20/state/stop_before_start.hpp>
#include <iso15118/ev/detail/d20/context_helper.hpp>
#include <iso15118/ev/feedback.hpp>
#include <iso15118/message/authorization.hpp>
#include <iso15118/message/authorization_setup.hpp>

namespace iso15118::ev::d20::state {

std::optional<message_20::datatypes::Authorization>
select_payment(const std::vector<config::Payment>& preferred, const message_20::AuthorizationSetupResponse& response) {
    const auto& offered = response.authorization_services;
    if (std::find(preferred.begin(), preferred.end(), config::Payment::ExternalPayment) != preferred.end() &&
        std::find(offered.begin(), offered.end(), message_20::datatypes::Authorization::EIM) != offered.end()) {
        return message_20::datatypes::Authorization::EIM;
    }
    return std::nullopt;
}

message_20::AuthorizationSetupRequest AuthorizationSetup::make_request() {
    return {};
}

void AuthorizationSetup::enter() {
    m_ctx.feedback.selection_phase(config::Phase::Auth20);
    logf_debug("Enter state: AuthorizationSetup");
}

Result AuthorizationSetup::feed(Event ev) {
    if (ev != Event::V2GTP_MESSAGE) {
        return Result::ignored();
    }

    const auto variant = m_ctx.pull_response();

    const auto* res = expect_response<message_20::AuthorizationSetupResponse>(m_ctx, *variant);
    if (res == nullptr) {
        return Result::stopping();
    }

    if (auto stop = stop_before_start(m_ctx)) {
        return std::move(*stop);
    }

    EVSESessionInfo info{};

    if (res->certificate_installation_service) {
        // TODO(mlitre): Implement certificate installation service
        logf_warning("EVSE supports certificate installation service, but this is not implemented in the EV yet.");
        info.certificate_installation_service = true;
    }

    // Save the offered authorization services so they can be reported to the EV and
    // checked for EIM before an AuthorizationRequest is built.
    info.auth_services = res->authorization_services;

    if (std::holds_alternative<message_20::datatypes::PnC_ASResAuthorizationMode>(res->authorization_mode)) {
        const auto& pnc_auth_mode =
            std::get<message_20::datatypes::PnC_ASResAuthorizationMode>(res->authorization_mode);
        info.supported_providers = pnc_auth_mode.supported_providers;
        info.gen_challenge = pnc_auth_mode.gen_challenge;
    }

    m_ctx.feedback.evse_session_info(info);

    if (!select_payment(m_ctx.options().payment, *res)) {
        m_ctx.feedback.no_match({config::Mismatch::NoCommonPayment, ProtocolId::ISO15118_20});
        return to_session_stop(m_ctx, session::StopReason::EvStop);
    }

    m_ctx.send_request(Authorization::make_request());
    return m_ctx.create_state<Authorization>();
}

} // namespace iso15118::ev::d20::state
