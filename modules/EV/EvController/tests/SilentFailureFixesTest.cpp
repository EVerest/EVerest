// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "../main/CurvePlayer.hpp"
#include "../main/FsmContext.hpp"
#include "../main/SocIntegrator.hpp"
#include "../main/states/SlacMatching.hpp"
#include "../main/states/V2GNegotiating.hpp"
#include "TestFixture.hpp"

#include <catch2/catch_test_macros.hpp>
#include <everest_api_types/ev_controller/codec.hpp>
#include <everest_api_types/ev_controller/json_codec.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <variant>

using namespace module;
using namespace module::test;
namespace api = everest::lib::API::V1_0::types::ev_controller;

TEST_CASE("Enum to_json throws on out-of-range value", "[evctl][codec][to_json]") {

    SECTION("CommandAckStatus out-of-range throws std::out_of_range") {
        // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange): deliberately invalid value to test rejection
        auto bogus = static_cast<api::CommandAckStatus>(9999);
        nlohmann::json j;
        REQUIRE_THROWS_AS(api::to_json(j, bogus), std::out_of_range);
    }
}

TEST_CASE("V2GNegotiating::enter routes to Faulted when iso_start_charging returns false", "[evctl][v2g]") {
    using namespace module;
    using EK = module::EventKind;

    SECTION("a start the session refuses in an ISO mode carries message on the InternalFault") {
        TestFixture fx;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        fx.mocks.iso.next_start_charging_result = false;

        V2GNegotiating s{*ctx};
        s.enter();

        CHECK_FALSE(ctx->vars.last_fault.has_value());

        auto it = std::find_if(fx.timer.enqueued_events.begin(), fx.timer.enqueued_events.end(),
                               [](const module::Event& e) { return kind_of(e) == EK::InternalFault; });
        REQUIRE(it != fx.timer.enqueued_events.end());
        auto p = std::get<InternalFault>(it->payload);
        CHECK(p.type == api::FaultType::Internal);
        REQUIRE(p.message.has_value());
        CHECK(value_of(p.message) == "iso_start_charging rejected");
        CHECK(fx.timer.state_timer_arms.empty());
    }

    SECTION("AcIec charge mode (iso_start_charging returns false for AcIec) enqueues InternalFault") {
        TestFixture fx;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);

        V2GNegotiating s{*ctx};
        s.enter();

        CHECK_FALSE(ctx->vars.last_fault.has_value());
        auto it = std::find_if(fx.timer.enqueued_events.begin(), fx.timer.enqueued_events.end(),
                               [](const module::Event& e) { return kind_of(e) == EK::InternalFault; });
        REQUIRE(it != fx.timer.enqueued_events.end());
        auto p = std::get<InternalFault>(it->payload);
        CHECK(p.type == api::FaultType::Internal);
        REQUIRE(p.message.has_value());
        CHECK(value_of(p.message) == "iso_start_charging rejected");
    }
}

TEST_CASE("transition_to_fault does not reuse a stale message of the same type", "[evctl][fault]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->vars.last_fault =
        api::FaultReport{api::FaultType::Internal, std::string{"rich precondition message"}, std::nullopt};

    InternalFault params{api::FaultType::Internal, std::nullopt};
    auto result = transition_to_fault(*ctx, params);

    REQUIRE(ctx->vars.last_fault.has_value());
    CHECK(ctx->vars.last_fault->type == api::FaultType::Internal);
    CHECK_FALSE(ctx->vars.last_fault->message.has_value());
    REQUIRE(result.new_state);
}

TEST_CASE("transition_to_fault replaces last_fault when the software fault type differs", "[evctl][fault]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->vars.last_fault = api::FaultReport{api::FaultType::Internal, std::string{"stale message"}, std::nullopt};

    InternalFault params{api::FaultType::V2GTimeout, std::nullopt};
    auto result = transition_to_fault(*ctx, params);

    REQUIRE(ctx->vars.last_fault.has_value());
    CHECK(ctx->vars.last_fault->type == api::FaultType::V2GTimeout);
    CHECK_FALSE(ctx->vars.last_fault->message.has_value());
    REQUIRE(result.new_state);
}

// A peer's `present` flag is the single signal for "this peer is wired".
// build_peer_actions / make_peer_actions set the flag in the same block that
// wires the functions, so `present == true` implies every function of that
// peer is callable. A partially wired peer (some functions set, some null)
// cannot be expressed.
TEST_CASE("PeerActions presence implies all of a peer's functions are callable", "[evctl][peers]") {
    TestFixture fx;

    SECTION("iso peer: every iso function is invocable, not null") {
        auto ctx = fx.make_ctx();
        CHECK(static_cast<bool>(ctx->peer_actions.iso.start_charging));
        CHECK(static_cast<bool>(ctx->peer_actions.iso.stop_charging));
        CHECK(static_cast<bool>(ctx->peer_actions.iso.pause_charging));
        CHECK(static_cast<bool>(ctx->peer_actions.iso.update_soc));
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ctx->patch_car(car_patch("ISO15118_2", "DC"));
        CHECK(ctx->iso_start_charging());
        REQUIRE_NOTHROW(ctx->iso_stop_charging());
        REQUIRE_NOTHROW(ctx->iso_pause_charging());
        REQUIRE_NOTHROW(ctx->iso_update_soc(42.0f));
    }

    SECTION("absent slac peer: trigger returns false") {
        auto ctx = fx.make_ctx();
        ctx->peer_actions.slac = {};
        REQUIRE_FALSE(ctx->peer_actions.slac.present);
        CHECK_FALSE(ctx->slac_trigger_matching());
    }
}

// Out-of-band error raise/clear is routed onto the loop thread: the MQTT
// command router only enqueues a RaiseErrorCmd / ClearErrorCmd, and the loop
// thread flushes it and drives FsmContext::raise_error / clear_error. These
// pin the loop-thread behavior, including the no-op clear that publishes a
// Rejected ack instead of silently doing nothing.
TEST_CASE("raise_error / clear_error route through the loop thread", "[evctl][errors]") {
    TestFixture fx;

    SECTION("raise_error drives the error sink with the parsed args") {
        auto ctx = fx.make_ctx();
        RaiseErrorCmd cmd;
        cmd.type = "generic/VendorError";
        cmd.sub_type = "sub";
        cmd.message = "boom";
        cmd.severity = Everest::error::Severity::High;
        ctx->raise_error(cmd);
        REQUIRE(fx.mocks.error_raises.size() == 1);
        CHECK(fx.mocks.error_raises[0] == "raise(type=generic/VendorError,sub=sub,msg=boom)");
        CHECK(fx.mocks.error_clears.empty());
    }

    SECTION("clear_error of an active error reaches the sink") {
        auto ctx = fx.make_ctx();
        fx.mocks.active_errors.emplace_back("generic/VendorError", "sub");
        ClearErrorCmd cmd;
        cmd.type = "generic/VendorError";
        cmd.sub_type = "sub";
        ctx->clear_error(cmd);
        REQUIRE(fx.mocks.error_clears.size() == 1);
        CHECK(fx.mocks.error_clears[0] == "clear(type=generic/VendorError,sub=sub)");
    }

    SECTION("clear_error of an inactive error is a no-op with a Rejected ack") {
        auto ctx = fx.make_ctx();
        ClearErrorCmd cmd;
        cmd.type = "generic/VendorError";
        cmd.sub_type = "sub";
        ctx->clear_error(cmd);
        CHECK(fx.mocks.error_clears.empty());
        auto ack_topic = fx.topics.everest_to_extern("command_ack");
        auto it = std::find_if(fx.sink.records.begin(), fx.sink.records.end(),
                               [&](const auto& kv) { return kv.first == ack_topic; });
        REQUIRE(it != fx.sink.records.end());
        auto ack = api::deserialize<api::CommandAck>(it->second);
        CHECK(ack.command == "clear_error");
        CHECK(ack.status == api::CommandAckStatus::Rejected);
        REQUIRE(ack.reason.has_value());
        CHECK(value_of(ack.reason) == "no such error active");
    }

    // A clear that names no sub-type is the wildcard that clears every sub-type of the error.
    // is_error_active matches the exact (type, sub_type) pair, so pre-checking it against ""
    // rejected every error that had been raised with one, and told the operator nothing was
    // active while the error stayed latched.
    SECTION("clear_error without a sub-type clears an error raised with one") {
        auto ctx = fx.make_ctx();
        fx.mocks.active_errors.emplace_back("generic/CommunicationFault", "cable");
        ClearErrorCmd cmd;
        cmd.type = "generic/CommunicationFault";
        cmd.sub_type = std::nullopt;
        ctx->clear_error(cmd);
        REQUIRE(fx.mocks.error_clears.size() == 1);
        CHECK(fx.mocks.error_clears[0] == "clear(type=generic/CommunicationFault,sub=)");
        auto ack_topic = fx.topics.everest_to_extern("command_ack");
        CHECK(std::none_of(fx.sink.records.begin(), fx.sink.records.end(),
                           [&](const auto& kv) { return kv.first == ack_topic; }));
    }

    SECTION("RaiseError / ClearError events round-trip through the queue") {
        Event raise_ev{RaiseErrorCmd{"generic/VendorError", "s", "m", Everest::error::Severity::High}};
        Event clear_ev{ClearErrorCmd{"generic/VendorError", std::nullopt}};
        CHECK(kind_of(raise_ev) == EventKind::RaiseError);
        CHECK(kind_of(clear_ev) == EventKind::ClearError);
        REQUIRE(std::get_if<RaiseErrorCmd>(&raise_ev.payload) != nullptr);
        REQUIRE(std::get_if<ClearErrorCmd>(&clear_ev.payload) != nullptr);
        CHECK(std::get_if<RaiseErrorCmd>(&raise_ev.payload)->message == "m");
    }

    SECTION("error sink absent: raise/clear are silent no-ops") {
        auto ctx = fx.make_ctx();
        ctx->peer_actions.error = {};
        REQUIRE_FALSE(ctx->peer_actions.error.present);
        RaiseErrorCmd rc;
        rc.type = "generic/VendorError";
        REQUIRE_NOTHROW(ctx->raise_error(rc));
        ClearErrorCmd cc;
        cc.type = "generic/VendorError";
        REQUIRE_NOTHROW(ctx->clear_error(cc));
        CHECK(fx.mocks.error_raises.empty());
        CHECK(fx.mocks.error_clears.empty());
    }
}
