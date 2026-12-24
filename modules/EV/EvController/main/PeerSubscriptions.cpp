// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "PeerSubscriptions.hpp"

#include "Events.hpp"

#include <generated/types/board_support_common.hpp>
#include <generated/types/evse_manager.hpp>
#include <generated/types/slac.hpp>

namespace module {

std::optional<Event> inlet_voltage_event(const ::types::ev_board_support::InletVoltage& sample) {
    if (sample.circuit != ::types::ev_board_support::InletCircuit::DC)
        return std::nullopt;
    return Event{DcInletVoltage{sample.voltage_V, sample.timestamp}};
}

void setup_peer_subscriptions(EvCtlRuntime& rt, EvController& mod) {
    mod.r_ev_board_support->subscribe_bsp_event(
        [&rt](const ::types::board_support_common::BspEvent& ev) { rt.enqueue(Event{BspEventPayload{ev}}); });
    mod.r_ev_board_support->subscribe_bsp_measurement([&rt](const ::types::board_support_common::BspMeasurement& m) {
        rt.enqueue(Event{BspMeasurementPayload{m.cp_pwm_duty_cycle, m.rcd_current_mA, m.proximity_pilot}});
    });
    mod.r_ev_board_support->subscribe_inlet_voltage([&rt](const ::types::ev_board_support::InletVoltage& sample) {
        if (auto event = inlet_voltage_event(sample))
            rt.enqueue(std::move(*event));
    });
    mod.r_ev_board_support->subscribe_ev_info(
        [&rt](const ::types::evse_manager::EVInfo& info) { rt.enqueue(Event{EvInfoPayload{info}}); });

    if (!mod.r_inlet_lock.empty()) {
        const auto& peer = mod.r_inlet_lock.front();
        peer->subscribe_lock_state([&rt](auto raw) { rt.enqueue(Event{InletLockUpdate{raw}}); });
        using Error = InletLockUpdate::Error;
        const auto on_error = [&rt](Error error) {
            return [&rt, error](const auto&) { rt.enqueue(Event{InletLockUpdate{error}}); };
        };
        peer->subscribe_error("connector_lock/ConnectorLockFailedLock", on_error(Error::LockFailed),
                              on_error(Error::LockCleared));
        peer->subscribe_error("connector_lock/ConnectorLockFailedUnlock", on_error(Error::UnlockFailed),
                              on_error(Error::UnlockCleared));
    }

    if (!mod.r_slac.empty()) {
        mod.r_slac[0]->subscribe_state([&rt](const ::types::slac::State& s) {
            rt.enqueue(Event{SlacStatePayload{::types::slac::state_to_string(s)}});
        });
    }
}

} // namespace module
