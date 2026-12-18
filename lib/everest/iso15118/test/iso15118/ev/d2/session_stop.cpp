// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <catch2/catch_test_macros.hpp>

#include "helper.hpp"

#include <iso15118/ev/d2/state/session_stop.hpp>

using namespace iso15118;

TEST_CASE("ISO 15118-2 reports an explicit end on any SessionStopRes for this session", "[legacy-stop-ack]") {
    int acknowledgments = 0;
    ev::feedback::Callbacks callbacks{};
    callbacks.session_stop_acknowledged = [&] { ++acknowledgments; };
    PrimedState<ev::d2::state::SessionStop> primed{callbacks, d2_no_seed, ev::session::StopReason::EvStop};
    auto response = d2_ok<message_2::SessionStopResponse>();
    int expected = 0;
    SECTION("accepted") {
        expected = 1;
    }
    SECTION("rejected") {
        expected = 1;
        response.response_code = message_2::datatypes::ResponseCode::FAILED_SequenceError;
    }
    SECTION("wrong session") {
        response.header.session_id = D2_WRONG_SESSION_ID;
    }
    REQUIRE(acknowledgments == 0);
    primed.handle_response(response);
    REQUIRE(primed.feed(ev::d2::Event::V2GTP_MESSAGE).output == ev::d2::Disposition::Stopping);
    CHECK(acknowledgments == expected);
}
