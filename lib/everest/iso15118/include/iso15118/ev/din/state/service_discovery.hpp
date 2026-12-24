// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <iso15118/ev/d2/state/service_discovery.hpp>
#include <iso15118/ev/din/context.hpp>
#include <iso15118/ev/din/states.hpp>

namespace iso15118::ev::din::state {

std::optional<d2::state::ChargeService> select_service(const std::vector<config::TransferMode>& preferred,
                                                       const message_din::ServiceDiscoveryResponse& response);
std::optional<config::Payment> select_payment(const std::vector<config::Payment>& preferred,
                                              const message_din::ServiceDiscoveryResponse& response);

struct ServiceDiscovery : public StateBase {
    ServiceDiscovery(Context& ctx) : StateBase(ctx, StateID::ServiceDiscovery) {
    }

    void enter() final;
    Result feed(Event) final;
};

} // namespace iso15118::ev::din::state
