// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include "../StateBase.hpp"

namespace module {

class Disabled final : public StateBase {
public:
    explicit Disabled(FsmContext& ctx, bool release_dc = false) : StateBase(ctx), m_release_dc(release_dc) {
    }
    void enter() override;
    StateId get_id() const override {
        return StateId::Disabled;
    }

protected:
    Result on_event(EventType ev) override;

private:
    bool m_release_dc;
};

} // namespace module
