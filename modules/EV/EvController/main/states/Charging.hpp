// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include "../StateBase.hpp"

namespace module {

class Charging final : public StateBase {
public:
    enum class Entry {
        BeforePower,
        CpClosed
    };
    explicit Charging(FsmContext& ctx, Entry entry = Entry::BeforePower) : StateBase(ctx), m_entry(entry) {
    }
    void enter() override;
    StateId get_id() const override {
        return StateId::Charging;
    }

protected:
    Result on_event(EventType ev) override;
    void on_leave() override;

private:
    void start_transfer();
    Entry m_entry;
    bool m_waiting_for_lock{false};
    bool m_pwm_running{false};
};

} // namespace module
