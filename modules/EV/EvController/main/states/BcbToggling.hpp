// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include "../StateBase.hpp"

namespace module {

class BcbToggling final : public StateBase {
public:
    using StateBase::StateBase;
    void enter() override;
    StateId get_id() const override {
        return StateId::BcbToggling;
    }

protected:
    Result on_event(EventType ev) override;
};

} // namespace module
