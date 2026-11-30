// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <iso15118/message/service_discovery.hpp>

#include "../states.hpp"

namespace iso15118::ev::d20::state {

message_20::ServiceDiscoveryRequest make_discovery_request(const std::vector<config::Service>& services);
std::vector<config::Service> common_services(const std::vector<config::Service>& services,
                                             const message_20::ServiceDiscoveryResponse& response);

struct ServiceDiscovery : public StateBase {
public:
    ServiceDiscovery(Context& ctx) : StateBase(ctx, StateID::ServiceDiscovery) {
    }

    void enter() final;

    Result feed(Event) final;
};

} // namespace iso15118::ev::d20::state
