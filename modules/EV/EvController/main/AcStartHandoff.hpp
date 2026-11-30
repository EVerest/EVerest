// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include "Events.hpp"

#include <everest/util/async/monitor.hpp>

#include <stdexcept>

namespace module {

class AcStartHandoff {
public:
    template <typename Push> void push(Event event, Push enqueue) {
        auto state = m_state.handle();
        const auto* negotiation = std::get_if<IsoNegotiationEvt>(&event.payload);
        const auto* milestone = negotiation ? std::get_if<IsoMilestone>(&negotiation->value) : nullptr;
        if (milestone && *milestone == IsoMilestone::PowerReady) {
            *state = {event.iso_session, false};
        } else if (event.iso_session == 0 || event.iso_session == state->session) {
            if (milestone && *milestone == IsoMilestone::PowerDeliveryStartSent)
                state->written = true;
            else if (!state->written && cancels_start(event))
                state->session = 0;
        }
        enqueue(std::move(event));
        m_state.notify_one();
    }

    template <typename Grant, typename Close>
    void permit(std::chrono::milliseconds write_timeout, Grant grant, Close close_cp) {
        auto state = m_state.handle();
        if (state->session == 0)
            return;
        grant();
        if (!state.wait_for([&] { return state->written || state->session == 0; }, write_timeout)) {
            *state = {};
            throw std::runtime_error("AC PowerDelivery Start write timed out");
        }
        const bool written = state->written;
        *state = {};
        state.unlock();
        if (written)
            close_cp();
    }

private:
    struct State {
        std::uint32_t session{};
        bool written{};
    };
    everest::lib::util::monitor<State> m_state;

    static bool cancels_start(const Event& event) {
        if (const auto* bsp = std::get_if<BspEventPayload>(&event.payload)) {
            using Pilot = ::types::board_support_common::Event;
            const auto pilot = bsp->bsp_event.event;
            return pilot == Pilot::Disconnected || pilot == Pilot::E || pilot == Pilot::F;
        }
        if (const auto* lock = std::get_if<InletLockUpdate>(&event.payload)) {
            const auto* error = std::get_if<InletLockUpdate::Error>(&lock->value);
            return error && *error == InletLockUpdate::Error::LockFailed;
        }
        return std::holds_alternative<DisableCmd>(event.payload) ||
               std::holds_alternative<StopSessionCmd>(event.payload) ||
               std::holds_alternative<InternalFault>(event.payload) ||
               std::holds_alternative<ShutdownEvt>(event.payload) ||
               std::holds_alternative<IsoStopFromChargerEvt>(event.payload) ||
               std::holds_alternative<IsoV2GFinishedEvt>(event.payload);
    }
};

} // namespace module
