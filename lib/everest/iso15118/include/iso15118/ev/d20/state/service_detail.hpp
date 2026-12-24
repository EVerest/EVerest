// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <iso15118/message/service_detail.hpp>

#include "../states.hpp"

namespace iso15118::ev::d20::state {

struct ChosenSet {
    std::uint16_t id;
    SelectedService selection;
};

struct NoCompatibleSet {};
struct VoltageOutOfRange {
    float offered_v;
};

std::variant<ChosenSet, NoCompatibleSet, VoltageOutOfRange>
choose_parameter_set(config::Service service, const message_20::ServiceDetailResponse& response,
                     const config::D20SessionConfig& config, std::uint8_t phases,
                     std::optional<config::AcVoltageRange> voltage);

struct ServiceDetail : public StateBase {
public:
    ServiceDetail(Context& ctx) : StateBase(ctx, StateID::ServiceDetail) {
    }

    static message_20::ServiceDetailRequest make_request(message_20::datatypes::ServiceCategory service);

    void enter() final;

    Result feed(Event) final;
};

} // namespace iso15118::ev::d20::state
