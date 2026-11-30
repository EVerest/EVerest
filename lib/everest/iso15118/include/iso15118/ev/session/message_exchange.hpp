// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

#include <iso15118/detail/helper.hpp>
#include <iso15118/io/stream_view.hpp>
#include <iso15118/v2gtp/sdp.hpp>

namespace iso15118::ev::session {

// Request/response slots for one EV session, for every protocol generation. The EV is the inverse of
// the SECC: it encodes requests and decodes responses. `Codec` supplies `Variant`, `Type`,
// `serialize(msg, view)`, `type_of<Msg>()` and `payload_type_of<Msg>()`; the last is what differs
// between generations, since ISO 15118-20 splits its messages across V2GTP payload types while
// ISO 15118-2 and DIN SPEC 70121 send everything as 0x8001.
template <typename Codec> class MessageExchange {
public:
    using Variant = typename Codec::Variant;
    using Type = typename Codec::Type;

    MessageExchange() = default;

    // Serialization is deferred to transmit time; exactly one request may be pending.
    // Queueing a second one is a protocol violation, so it throws instead of reaching the wire.
    template <typename Msg> void set_request(const Msg& msg, std::function<void()> on_sent = {}) {
        if (request.has_value()) {
            throw std::logic_error("EV request slot already occupied: a state produced a request while a previous "
                                   "one is still pending");
        }
        PendingRequest entry;
        entry.serialize = [msg](io::StreamOutputView view) { return Codec::serialize(msg, view); };
        entry.type = Codec::template type_of<Msg>();
        entry.on_sent = std::move(on_sent);
        entry.payload_type = Codec::template payload_type_of<Msg>();
        request = std::move(entry);
    }

    // Already-encoded EXI (a request the EV signed itself, Plug & Charge). The payload type comes
    // from the caller because pre-encoded bytes carry no message type to look it up from.
    void set_raw_request(std::vector<uint8_t> exi, Type type, v2gtp::PayloadType payload_type) {
        if (request.has_value()) {
            throw std::logic_error("EV request slot already occupied");
        }
        PendingRequest entry;
        entry.serialize = [exi = std::move(exi)](io::StreamOutputView view) {
            if (exi.size() > view.payload_len) {
                throw std::runtime_error("raw request exceeds the output buffer");
            }
            std::copy(exi.begin(), exi.end(), view.payload);
            return exi.size();
        };
        entry.type = type;
        entry.payload_type = payload_type;
        request = std::move(entry);
    }

    bool has_request() const {
        return request.has_value();
    }

    // Drop the pending request without encoding it. take_request() runs the deferred serializer and
    // reports a failure if it cannot; a caller that is tearing the session down wants neither.
    void discard() {
        request.reset();
        on_wire_sent = {};
    }

    // EXI bytes of the pending request; nullopt on no request or encode failure.
    std::optional<std::pair<std::vector<uint8_t>, v2gtp::PayloadType>> take_request() {
        if (not request.has_value()) {
            logf_error("take_request called with no pending request");
            return std::nullopt;
        }
        auto entry = std::move(request.value());
        request.reset();
        try {
            const auto size = entry.serialize(io::StreamOutputView{out_buffer.data(), out_buffer.size()});
            on_wire = entry.type;
            on_wire_sent = std::move(entry.on_sent);
            return std::make_pair(std::vector<uint8_t>(out_buffer.begin(), out_buffer.begin() + size),
                                  entry.payload_type);
        } catch (const std::exception& e) {
            logf_error("EV request encode failed (buffer=%zu bytes): %s", out_buffer.size(), e.what());
            return std::nullopt;
        }
    }

    void notify_request_sent() {
        call_if_available(std::exchange(on_wire_sent, {}));
    }

    void set_response(std::unique_ptr<Variant> new_response) {
        if (response) {
            throw std::runtime_error("Previous V2G message has not been handled yet");
        }
        response = std::move(new_response);
        on_wire = Type::None;
        on_wire_sent = {};
    }

    // [V2G2-440] [V2G20-440]: only a decoded response to the request on the wire is valid. A request's
    // response follows it in every Type enum, as each type.hpp's CREATE_TYPE_TRAITS asserts.
    bool answers_request_on_wire(const Variant& candidate) const {
        return on_wire != Type::None and candidate.get_error().empty() and
               candidate.get_type() == static_cast<Type>(static_cast<int>(on_wire) + 1);
    }

    std::unique_ptr<Variant> pull_response() {
        if (not response) {
            throw std::runtime_error("Tried to access V2G message, but there is none");
        }
        return std::move(response);
    }

    Type peek_response_type() const {
        if (not response) {
            return Type::None;
        }
        return response->get_type();
    }

private:
    // A PaymentDetailsReq carries a contract chain (leaf + up to 4 sub certificates) plus signature.
    static constexpr std::size_t OUT_BUFFER_SIZE = 8192;

    struct PendingRequest {
        std::function<std::size_t(io::StreamOutputView)> serialize;
        std::function<void()> on_sent;
        Type type{Type::None};
        v2gtp::PayloadType payload_type{v2gtp::PayloadType::SAP};
    };

    std::function<void()> on_wire_sent;
    std::optional<PendingRequest> request;
    std::unique_ptr<Variant> response{nullptr};
    // Sent and not yet answered.
    Type on_wire{Type::None};

    std::array<uint8_t, OUT_BUFFER_SIZE> out_buffer{};
};

} // namespace iso15118::ev::session
