// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include "../StateBase.hpp"

namespace module {

class Done final : public StateBase {
public:
    Done(FsmContext& ctx, bool ac) : StateBase(ctx), m_ac(ac) {
    }
    StateId get_id() const override {
        return StateId::Done;
    }
    void enter() override;

private:
    Result on_event(EventType ev) override;
    bool m_ac;
};

} // namespace module
