// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include "../StateBase.hpp"

#include <cstdint>

namespace module {

class Plugged final : public StateBase {
public:
    explicit Plugged(FsmContext& ctx_, bool charger_restart = false) :
        StateBase(ctx_), m_restart(charger_restart ? ChargerRestart::Settle : ChargerRestart::None) {
    }
    void enter() override;
    StateId get_id() const override {
        return StateId::Plugged;
    }

protected:
    Result on_event(EventType ev) override;

private:
    void prepare_session();
    Result select_on_pilot();
    bool m_awaiting_hlc_offer{false};
    bool m_iso_pwm_waiting{false};
    // The steps of EvManager's arm_restart_after_charger_stop
    // (car_simulation.cpp:720): settle 2 s, then wait for running PWM.
    enum class ChargerRestart : std::uint8_t {
        None,
        Settle,
        AwaitPwm,
    };
    ChargerRestart m_restart;
};

} // namespace module
