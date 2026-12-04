// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include "../StateBase.hpp"

namespace module {
class AcBasic final : public StateBase {
public:
    using StateBase::StateBase;
    StateId get_id() const override {
        return StateId::AcBasic;
    }
    void enter() override;

protected:
    Result on_event(EventType ev) override;
};

bool basic_ac_available(const FsmContext& ctx);
StateBase::Result basic_ac_or_mismatch(FsmContext& ctx, API_types::ev_controller::MismatchReason reason);
} // namespace module
