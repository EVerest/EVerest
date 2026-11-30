// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <algorithm>

#include <iso15118/detail/helper.hpp>
#include <iso15118/ev/d20/context.hpp>
#include <iso15118/ev/d20/state/service_detail.hpp>
#include <iso15118/ev/d20/state/service_discovery.hpp>
#include <iso15118/ev/d20/state/stop_before_start.hpp>
#include <iso15118/ev/detail/d20/context_helper.hpp>
#include <iso15118/message/service_discovery.hpp>

namespace iso15118::ev::d20::state {

message_20::ServiceDiscoveryRequest make_discovery_request(const std::vector<config::Service>& services) {
    message_20::ServiceDiscoveryRequest req;
    auto& ids = req.supported_service_ids.emplace();
    for (const auto service : services) {
        ids.push_back(message_20::to_underlying_value(service));
    }
    return req;
}

std::vector<config::Service> common_services(const std::vector<config::Service>& services,
                                             const message_20::ServiceDiscoveryResponse& response) {
    std::vector<config::Service> common;
    const auto& offered = response.energy_transfer_service_list;
    for (auto service : services) {
        if (std::any_of(offered.begin(), offered.end(), [&](const auto& item) { return item.service_id == service; })) {
            common.push_back(service);
        }
    }
    return common;
}

void ServiceDiscovery::enter() {
    m_ctx.feedback.selection_phase(config::Phase::Discovery20);
    logf_debug("Enter state: ServiceDiscovery");
}

Result ServiceDiscovery::feed(Event ev) {
    if (ev != Event::V2GTP_MESSAGE) {
        return Result::ignored();
    }

    const auto variant = m_ctx.pull_response();

    const auto* res = expect_response<message_20::ServiceDiscoveryResponse>(m_ctx, *variant);
    if (res == nullptr) {
        return Result::stopping();
    }

    if (auto stop = stop_before_start(m_ctx)) {
        return std::move(*stop);
    }

    auto common = common_services(m_ctx.services(), *res);
    if (common.empty()) {
        m_ctx.feedback.no_match({config::Mismatch::NoCommonService, ProtocolId::ISO15118_20});
        return to_session_stop(m_ctx, session::StopReason::EvStop);
    }

    m_ctx.set_services(std::move(common));
    m_ctx.send_request(ServiceDetail::make_request(m_ctx.selected_service()));
    return m_ctx.create_state<ServiceDetail>();
}

} // namespace iso15118::ev::d20::state
