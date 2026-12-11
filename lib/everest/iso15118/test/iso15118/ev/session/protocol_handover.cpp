// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
//
// SupportedAppProtocol negotiation over a multi-generation offer: the schema id the
// SECC picks is mapped back to a protocol generation through SessionOptions::offered_protocols.
// Only the ISO 15118-20 engine exists, so anything else hands over into a stopped session.

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <memory>
#include <vector>

#include <iso15118/message/session_setup.hpp>
#include <iso15118/message/supported_app_protocol.hpp>
#include <iso15118/message_2/session_setup.hpp>
#include <iso15118/message_2/variant.hpp>

#include <iso15118/ev/session/sap_offer.hpp>

#include "test_support.hpp"

using namespace iso15118;
using namespace std::chrono_literals;
using namespace iso15118::ev::test;

namespace {

using PT = v2gtp::PayloadType;

// DC offer of -20 (schema id 1) and -2 (schema id 2).
std::vector<ev::session::OfferedProtocol> dual_offer() {
    ev::session::SapOfferInput input;
    input.preferences.protocols = {ProtocolId::ISO15118_20, ProtocolId::ISO15118_2};
    return build_sap_offer(input);
}

std::unique_ptr<SessionFixture> dual_offer_fixture() {
    const auto offer = dual_offer();
    std::vector<message_20::SupportedAppProtocol> advertised;
    for (const auto& entry : offer) {
        advertised.push_back(entry.entry);
    }
    ev::d20::SessionOptions options;
    options.offered_protocols = offer;
    return std::make_unique<SessionFixture>("EVTESTID01", ev::session::SessionTiming{5ms, 100ms},
                                            ev::params::DcChargeParams{}, advertised,
                                            message_20::datatypes::ServiceCategory::DC, ev::params::AcChargeParams{},
                                            default_der_control_functions(), true, std::move(options));
}

message_20::SupportedAppProtocolResponse sap_response(uint8_t schema_id) {
    return {message_20::SupportedAppProtocolResponse::ResponseCode::OK_SuccessfulNegotiation, schema_id};
}

} // namespace

SCENARIO("ISO15118-20 EV Session maps the negotiated schema id back to a protocol generation") {
    GIVEN("a Session offering ISO 15118-20 (schema 1) and ISO 15118-2 (schema 2)") {
        auto fx = dual_offer_fixture();
        fx->session.start();
        REQUIRE(run_reactor_until(
            fx->reactor, [&]() { return fx->captured.size() >= 1; }, 1s));

        WHEN("the SECC selects schema id 2") {
            fx->session.on_bytes_received(frame_payload(PT::SAP, serialize_msg(sap_response(2))));

            THEN("ISO 15118-2 is reported and the -2 engine takes over with a SessionSetupReq") {
                REQUIRE(fx->selected_protocol == ProtocolId::ISO15118_2);
                REQUIRE(fx->session.selected_protocol() == ProtocolId::ISO15118_2);
                REQUIRE_FALSE(fx->session.is_finished());
                REQUIRE(run_reactor_until(
                    fx->reactor, [&]() { return fx->captured.size() > 1; }, 1s));
                const auto& frame = fx->captured.back();
                REQUIRE(header_payload_type(frame) == PT::SAP);
                uint32_t len_be;
                std::memcpy(&len_be, frame.data() + 4, sizeof(len_be));
                const message_2::Variant variant{
                    io::StreamInputView{frame.data() + io::SdpPacket::V2GTP_HEADER_SIZE, ntohl(len_be)}};
                REQUIRE(variant.get_if<message_2::SessionSetupRequest>() != nullptr);
            }
        }

        WHEN("the SECC selects a schema id that was never offered") {
            fx->session.on_bytes_received(frame_payload(PT::SAP, serialize_msg(sap_response(7))));

            THEN("the session stops and no protocol is reported") {
                REQUIRE(fx->session.is_finished());
                REQUIRE_FALSE(fx->selected_protocol.has_value());
                REQUIRE(fx->captured.size() == 1);
            }
        }

        WHEN("the SECC selects schema id 1") {
            fx->session.on_bytes_received(frame_payload(PT::SAP, serialize_msg(sap_response(1))));

            THEN("ISO 15118-20 is reported and the session proceeds to SessionSetup") {
                REQUIRE(fx->selected_protocol == ProtocolId::ISO15118_20);
                REQUIRE(run_reactor_until(
                    fx->reactor, [&]() { return fx->captured.size() >= 2; }, 1s));
                auto variant = decode_frame(fx->captured.back());
                REQUIRE(variant.get_if<message_20::SessionSetupRequest>() != nullptr);
                REQUIRE_FALSE(fx->session.is_finished());
            }
        }
    }

    GIVEN("a Session with an empty offered_protocols map") {
        SessionFixture fx;
        fx.session.start();
        REQUIRE(run_reactor_until(
            fx.reactor, [&]() { return fx.captured.size() >= 1; }, 1s));

        WHEN("the SECC selects schema id 1") {
            fx.session.on_bytes_received(frame_payload(PT::SAP, serialize_msg(sap_response(1))));

            THEN("every offered entry counts as ISO 15118-20 and the session proceeds") {
                REQUIRE(fx.selected_protocol == ProtocolId::ISO15118_20);
                REQUIRE(run_reactor_until(
                    fx.reactor, [&]() { return fx.captured.size() >= 2; }, 1s));
                REQUIRE_FALSE(fx.session.is_finished());
            }
        }
    }
}

SCENARIO("ISO15118-20 EV Session sends the offer set before start") {
    GIVEN("a Session offering -20 and -2, narrowed to -2 alone before start") {
        auto fx = dual_offer_fixture();
        ev::session::SapOfferInput input;
        input.preferences.protocols = {ProtocolId::ISO15118_2};
        fx->session.set_offer(build_sap_offer(input));
        fx->session.start();
        REQUIRE(run_reactor_until(
            fx->reactor, [&]() { return fx->captured.size() >= 1; }, 1s));

        THEN("the SupportedAppProtocolReq carries -2 alone") {
            auto variant = decode_frame(fx->captured.front());
            const auto* request = variant.get_if<message_20::SupportedAppProtocolRequest>();
            REQUIRE(request != nullptr);
            REQUIRE(request->app_protocol.size() == 1);
            REQUIRE(request->app_protocol[0].protocol_namespace == ISO2_NAMESPACE);
        }

        WHEN("the SECC selects schema id 1") {
            fx->session.on_bytes_received(frame_payload(PT::SAP, serialize_msg(sap_response(1))));

            THEN("the narrowed offer maps it to ISO 15118-2") {
                REQUIRE(fx->selected_protocol == ProtocolId::ISO15118_2);
            }
        }
    }
}

TEST_CASE("sap_refusal_ends_protocol_selection") {
    auto fx = dual_offer_fixture();
    fx->session.start();
    REQUIRE(run_reactor_until(
        fx->reactor, [&]() { return fx->captured.size() == 1; }, 1s));
    const message_20::SupportedAppProtocolResponse refusal{
        message_20::SupportedAppProtocolResponse::ResponseCode::Failed_NoNegotiation, std::nullopt};
    fx->session.on_bytes_received(frame_payload(PT::SAP, serialize_msg(refusal)));
    REQUIRE(fx->session.is_finished());
    REQUIRE(fx->captured.size() == 1);
    REQUIRE(fx->mismatches.size() == 1);
    REQUIRE_FALSE(fx->mismatches.front().negotiated_protocol);
    REQUIRE(fx->mismatches.front().reason == ev::config::Mismatch::NoCommonProtocol);
}
