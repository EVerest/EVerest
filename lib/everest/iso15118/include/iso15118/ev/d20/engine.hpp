// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include <everest/util/fsm/fsm.hpp>

#include <iso15118/io/stream_view.hpp>
#include <iso15118/message/v2g_message_type.hpp>
#include <iso15118/v2gtp/sdp.hpp>

#include <iso15118/session/protocol.hpp>

#include <iso15118/ev/d20/context.hpp>
#include <iso15118/ev/d20/states.hpp>
#include <iso15118/ev/session/fsm.hpp>

namespace iso15118::ev::d20 {

using FeedOutcome = ev::session::FeedOutcome<StateID>;

// Payload types the ISO 15118-20 ResponseVariant decodes. ISO 15118-20 spreads its messages over several
// of them, so unlike the pre-20 generations this is a set rather than a single value.
bool decodable_payload_type(v2gtp::PayloadType payload_type);

// ISO 15118-20 engine: MessageExchange + Context + FSM. Owned by the Session, one per protocol
// generation; the SupportedAppProtocol handshake runs here for every session.
class Engine {
public:
    Engine(feedback::Callbacks callbacks, message_20::datatypes::Identifier evcc_id,
           std::vector<message_20::SupportedAppProtocol> advertised_app_protocols, session::Latches& latches,
           everest::lib::util::monitor<params::DcChargeParams>& dc_params,
           everest::lib::util::monitor<params::AcChargeParams>& ac_params,
           message_20::datatypes::ServiceCategory energy_service, SessionOptions options);

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // Queues the SAP request and constructs the FSM.
    void start();
    // Replace the SAP offer; before start() only.
    void set_offer(std::vector<session::OfferedProtocol> offer);
    bool started() const;

    // Decodes @p view by payload type and stages it as the pending response. False when the payload
    // type is not one this generation decodes; the frame is then ignored [V2G20-800].
    bool stage_response(v2gtp::PayloadType payload_type, const io::StreamInputView& view);
    V2gMessageType peek_response_type() const;

    FeedOutcome feed(Event ev);

    void notify_request_sent() {
        message_exchange.notify_request_sent();
    }

    bool has_request() const;
    std::optional<std::pair<std::vector<uint8_t>, v2gtp::PayloadType>> take_request();
    void discard_request();

    // Response watchdog for a request sent from the current state.
    std::chrono::milliseconds response_timeout() const;
    // Bound for the current state's Ongoing polling loop, if it has one.
    std::optional<std::chrono::milliseconds> ongoing_timeout() const;
    bool is_welding_detection() const;

    std::chrono::milliseconds min_request_interval() const;
    std::optional<StateID> current_state() const;

    // Session-facing, engine-neutral surface (same on every generation's Engine).
    // Bad input is dropped, never fatal [V2G20-800].
    bool strict_framing() const {
        return false;
    }
    void stop();
    bool is_stopped() const;
    bool is_paused() const;
    std::optional<std::array<uint8_t, 8>> session_id() const;
    std::optional<ProtocolId> negotiated_protocol() const;
    ProtocolId protocol() const {
        return ProtocolId::ISO15118_20;
    }

    Context& context() {
        return ctx;
    }
    const Context& context() const {
        return ctx;
    }

private:
    MessageExchange message_exchange;
    Context ctx;
    std::optional<fsm::v2::FSM<StateBase>> fsm;
};

} // namespace iso15118::ev::d20
