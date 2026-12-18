// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <iso15118/ev/d2/state/service_discovery.hpp>

#include <algorithm>

#include <iso15118/detail/helper.hpp>
#include <iso15118/ev/d2/state/payment_service_selection.hpp>
#include <iso15118/ev/d2/state/session_stop.hpp>
#include <iso15118/ev/detail/d2/context_helper.hpp>
#include <iso15118/ev/detail/d2/state/service_discovery.hpp>

namespace iso15118::ev::d2::state {

std::optional<ChargeService> select_service(const std::vector<config::TransferMode>& preferred,
                                            const message_2::ServiceDiscoveryResponse& response) {
    const auto& offered = response.charge_service.supported_energy_transfer_mode;
    for (auto mode : preferred) {
        if (std::find(offered.begin(), offered.end(), mode) != offered.end()) {
            return ChargeService{mode, response.charge_service.service_id};
        }
    }
    return std::nullopt;
}

namespace service_discovery {

message_2::ServiceDiscoveryRequest create_request() {
    return {};
}

} // namespace service_discovery

void ServiceDiscovery::enter() {
    m_ctx.feedback.selection_phase(config::Phase::Discovery2);
    logf_debug("Enter state: ServiceDiscovery (ISO 15118-2)");
}

Result ServiceDiscovery::feed(Event ev) {
    if (ev != Event::V2GTP_MESSAGE) {
        return Result::ignored();
    }

    const auto variant = m_ctx.pull_response();
    const auto* res = expect_response<message_2::ServiceDiscoveryResponse>(m_ctx, *variant);
    if (res == nullptr) {
        return Result::stopping();
    }

    if (auto stop = stop_before_start(m_ctx)) {
        return std::move(*stop);
    }
    const auto& params = m_ctx.params();
    auto selected = select_service(params.preferences.transfer_modes, *res);
    const auto& offered = res->charge_service.supported_energy_transfer_mode;
    if (params.test_ac_cpd_on_dc_offer && !offered.empty() && std::all_of(offered.begin(), offered.end(), is_dc_mode)) {
        selected = ChargeService{config::TransferMode::AC_three_phase_core, res->charge_service.service_id};
    }
    if (!selected) {
        m_ctx.feedback.no_match({config::Mismatch::NoCommonService, ProtocolId::ISO15118_2});
        return to_session_stop(m_ctx, session::StopReason::EvStop);
    }
    m_ctx.select_transfer_mode(selected->mode);

    m_ctx.evse_info.selected_charge_service_id = selected->service_id;
    m_ctx.evse_info.payment_options = res->payment_option_list;
    m_ctx.evse_info.certificate_service_offered =
        res->service_list &&
        std::any_of(res->service_list->begin(), res->service_list->end(),
                    [](const dt::Service& service) { return service.service_id == dt::CERTIFICATE_SERVICE_ID; });

    return to_service_detail_or_payment_selection(m_ctx);
}

} // namespace iso15118::ev::d2::state
