// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include "../StateBase.hpp"

namespace module {

class V2GNegotiating final : public StateBase {
public:
    using StateBase::StateBase;
    void enter() override;
    StateId get_id() const override {
        return StateId::V2GNegotiating;
    }

protected:
    Result on_event(EventType ev) override;

private:
    API_types::ev_controller::Substate m_phase{API_types::ev_controller::Substate::SAP};
    std::optional<API_types::ev_controller::MismatchReason> m_mismatch;
    bool m_waiting_lock{false};
    bool m_power_ready{false};
    void publish_phase(API_types::ev_controller::Substate phase);
    Result on_negotiation(const IsoNegotiationEvt& update);
    Result before_power();
};

} // namespace module
