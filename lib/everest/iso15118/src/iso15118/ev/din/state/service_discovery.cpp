// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <iso15118/ev/din/state/service_discovery.hpp>

#include <algorithm>

#include <iso15118/detail/helper.hpp>
#include <iso15118/ev/detail/din/context_helper.hpp>
#include <iso15118/ev/detail/din/state/service_discovery.hpp>
#include <iso15118/ev/detail/din/state/service_payment_selection.hpp>
#include <iso15118/ev/detail/din/state/state_helper.hpp>
#include <iso15118/ev/din/state/service_payment_selection.hpp>

namespace iso15118::ev::din::state {

namespace {

std::optional<config::TransferMode> dc_component(dt::SupportedEnergyTransferMode offer) {
    using Offered = dt::SupportedEnergyTransferMode;
    switch (offer) {
    case Offered::DC_core:
    case Offered::AC_single_DC_core:
        return config::TransferMode::DC_core;
    case Offered::DC_extended:
    case Offered::AC_core1p_DC_extended:
    case Offered::AC_single_phase_three_phase_core_DC_extended:
    case Offered::AC_core3p_DC_extended:
        return config::TransferMode::DC_extended;
    default:
        return std::nullopt;
    }
}

} // namespace

std::optional<d2::state::ChargeService> select_service(const std::vector<config::TransferMode>& preferred,
                                                       const message_din::ServiceDiscoveryResponse& response) {
    const auto mode = dc_component(response.charge_service.energy_transfer_type);
    if (mode && std::find(preferred.begin(), preferred.end(), *mode) != preferred.end()) {
        return d2::state::ChargeService{*mode, response.charge_service.service_tag.service_id};
    }
    return std::nullopt;
}

std::optional<config::Payment> select_payment(const std::vector<config::Payment>& preferred,
                                              const message_din::ServiceDiscoveryResponse& response) {
    const auto& offered = response.payment_options;
    if (std::find(preferred.begin(), preferred.end(), config::Payment::ExternalPayment) != preferred.end() &&
        std::find(offered.begin(), offered.end(), dt::PaymentOption::ExternalPayment) != offered.end()) {
        return config::Payment::ExternalPayment;
    }
    return std::nullopt;
}

namespace service_discovery {

message_din::ServiceDiscoveryRequest create_request() {
    // service_scope and service_category omitted.
    return {};
}

} // namespace service_discovery

void ServiceDiscovery::enter() {
    m_ctx.feedback.selection_phase(config::Phase::Discovery2);
    logf_debug("Enter state: ServiceDiscovery (DIN 70121)");
}

Result ServiceDiscovery::feed(Event ev) {
    if (ev != Event::V2GTP_MESSAGE) {
        return Result::ignored();
    }

    const auto variant = m_ctx.pull_response();

    const auto* res = expect_response<message_din::ServiceDiscoveryResponse>(m_ctx, *variant);
    if (res == nullptr) {
        return Result::stopping();
    }

    if (auto stop = stop_before_start(m_ctx)) {
        return std::move(*stop);
    }
    const auto& params = m_ctx.params();
    const auto service = select_service(params.preferences.transfer_modes, *res);
    if (!service) {
        m_ctx.feedback.no_match({config::Mismatch::NoCommonService, ProtocolId::DIN70121});
        return to_session_stop(m_ctx, session::StopReason::EvStop);
    }
    m_ctx.feedback.selection_phase(config::Phase::Payment2);
    if (!select_payment(params.preferences.payment, *res)) {
        m_ctx.feedback.no_match({config::Mismatch::NoCommonPayment, ProtocolId::DIN70121});
        return to_session_stop(m_ctx, session::StopReason::EvStop);
    }
    m_ctx.select_transfer_mode(service->mode);
    m_ctx.send_request(service_payment_selection::create_request(service->service_id));
    return m_ctx.create_state<ServicePaymentSelection>();
}

} // namespace iso15118::ev::din::state
