// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "../main/EvCtlRuntime.hpp"
#include "../main/EventDispatch.hpp"
#include "../main/FsmContext.hpp"
#include "../main/states/BcbToggling.hpp"
#include "../main/states/ChargerFault.hpp"
#include "../main/states/Charging.hpp"
#include "../main/states/ChargingPwmPaused.hpp"
#include "../main/states/Disabled.hpp"
#include "../main/states/Faulted.hpp"
#include "../main/states/Paused.hpp"
#include "../main/states/Plugged.hpp"
#include "../main/states/SlacMatching.hpp"
#include "../main/states/Stopping.hpp"
#include "../main/states/Unplugged.hpp"
#include "../main/states/V2GNegotiating.hpp"
#include "TestFixture.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <everest/util/fsm/fsm.hpp>
#include <everest_api_types/ev_controller/codec.hpp>

#include <algorithm>
#include <memory>
#include <string>
#include <variant>

using namespace module;
using namespace module::test;
namespace api = everest::lib::API::V1_0::types::ev_controller;

TEST_CASE("FsmContext helpers and shortcuts", "[evctl][helpers]") {
    TestFixture fx;

    SECTION("transition_to_fault sets last_fault and returns Faulted") {
        auto ctx = fx.make_ctx();
        InternalFault p{api::FaultType::Internal, "diagnostic"};

        auto result = transition_to_fault(*ctx, p);

        REQUIRE(ctx->vars.last_fault.has_value());
        CHECK(value_of(ctx->vars.last_fault).type == api::FaultType::Internal);
        CHECK_FALSE(value_of(ctx->vars.last_fault).rcd_mA.has_value());
        REQUIRE(result.new_state != nullptr);
        CHECK(result.new_state->get_id() == StateId::Faulted);
        CHECK(result.unhandled == false);
    }

    SECTION("handle_query_state publishes state without transitioning") {
        auto ctx = fx.make_ctx();

        auto result = handle_query_state(*ctx, {api::State::Plugged, std::nullopt});

        CHECK(result.new_state == nullptr);
        CHECK(result.unhandled == false);
        auto topic = fx.topics.everest_to_extern("state");
        REQUIRE(topic_recorded(fx.sink, topic));
        auto decoded = published_state(payload_for(fx.sink, topic));
        CHECK(decoded == StateId::Plugged);
    }

    SECTION("transition_to_disabled clears BSP and ISO") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIso2);
        ctx->vars.last_fault = api::FaultReport{api::FaultType::Internal, std::nullopt, std::nullopt};

        auto result = transition_to_disabled(*ctx);

        // World faults are owned by EvDriverSim.
        CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "diode_fail"));
        CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "set_rcd_error"));
        CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=A)"));
        CHECK(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=false)"));
        CHECK(contains_substr(fx.mocks.bsp.records, "enable(value=false)"));
        CHECK(contains_substr(fx.mocks.iso.records, "stop_charging()"));
        CHECK_FALSE(ctx->vars.selected());
        CHECK_FALSE(ctx->vars.last_fault.has_value());
        REQUIRE(result.new_state != nullptr);
        CHECK(result.new_state->get_id() == StateId::Disabled);
    }

    SECTION("set_cp routes through peer_actions") {
        auto ctx = fx.make_ctx();
        ctx->set_cp(::types::ev_board_support::EvCpState::B);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=B)"));
    }

    SECTION("allow_power_on routes through peer_actions") {
        auto ctx = fx.make_ctx();
        ctx->allow_power_on(true);
        CHECK(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=true)"));
    }

    SECTION("set_desired_ac_params records calls and updates SimVars") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIso2);
        power_flowing(*ctx);
        ctx->vars.pwm_duty_cycle = 5;
        ctx->set_desired_ac_params(16.0f, true);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_ac_max_current(current=16)"));
        CHECK(contains_substr(fx.mocks.bsp.records, "set_three_phases(three_phases=true)"));
        CHECK(ctx->vars.charging_current_a == 16.0f);
        CHECK(ctx->vars.three_phases == true);
    }

    SECTION("An ISO start uses the active car and its DC parameters") {
        auto ctx = fx.make_ctx();
        CHECK_FALSE(ctx->iso_start_charging());
        ctx->patch_car(car_patch("ISO15118_2", "DC"));
        ctx->activate_car();
        REQUIRE(ctx->iso_start_charging());
        CHECK(ctx->vars.iso_session_active);
        CHECK(contains_substr(fx.mocks.iso.records, "set_dc_params("));
        CHECK(contains_substr(fx.mocks.iso.records, "start_charging(mode=DC_extended"));
    }

    SECTION("iso_update_soc records call") {
        auto ctx = fx.make_ctx();
        ctx->iso_update_soc(45.5f);
        CHECK(contains_substr(fx.mocks.iso.records, "update_soc(SoC=45.5)"));
    }

    SECTION("slac_trigger_matching records call and returns mock result") {
        auto ctx = fx.make_ctx();
        fx.mocks.slac.next_trigger_matching_result = true;
        CHECK(ctx->slac_trigger_matching() == true);
        CHECK(contains_substr(fx.mocks.slac.records, "trigger_matching()"));
    }

    SECTION("publish_e2m_state records topic+payload") {
        auto ctx = fx.make_ctx();
        ctx->publish_e2m_state({api::State::Plugged, std::nullopt});
        auto topic = fx.topics.everest_to_extern("state");
        REQUIRE(topic_recorded(fx.sink, topic));
        auto decoded = published_state(payload_for(fx.sink, topic));
        CHECK(decoded == StateId::Plugged);
    }

    SECTION("publish_e2m_command_ack records Rejected ack on command_ack topic") {
        auto ctx = fx.make_ctx();
        ctx->publish_e2m_command_ack("patch_car", "no_session_active");
        auto topic = fx.topics.everest_to_extern("command_ack");
        REQUIRE(topic_recorded(fx.sink, topic));
        auto decoded = api::deserialize<api::CommandAck>(payload_for(fx.sink, topic));
        CHECK(decoded.command == "patch_car");
        CHECK(decoded.status == api::CommandAckStatus::Rejected);
        REQUIRE(decoded.reason.has_value());
        CHECK(value_of(decoded.reason) == "no_session_active");
    }

    SECTION("publish_e2m_fault records fault topic+payload") {
        auto ctx = fx.make_ctx();
        api::FaultReport f{api::FaultType::V2GTimeout, std::nullopt, std::nullopt};
        ctx->publish_e2m_fault(f);
        auto topic = fx.topics.everest_to_extern("fault");
        REQUIRE(topic_recorded(fx.sink, topic));
        auto decoded = api::deserialize<api::FaultReport>(payload_for(fx.sink, topic));
        CHECK(decoded.type == api::FaultType::V2GTimeout);
    }

    SECTION("publish_e2m_ev_info records ev_info with current soc") {
        auto ctx = fx.make_ctx();
        ctx->vars.soc_pct = 75.0f;
        ctx->publish_e2m_ev_info();
        auto topic = fx.topics.everest_to_extern("ev_info");
        REQUIRE(topic_recorded(fx.sink, topic));
        auto decoded = api::deserialize<api::EvInfo>(payload_for(fx.sink, topic));
        CHECK(decoded.soc_pct == 75.0f);
    }
}

TEST_CASE("EvController group1 transitions", "[evctl][group1]") {
    TestFixture fx;
    const auto state_topic = fx.topics.everest_to_extern("state");
    const auto ack_topic = fx.topics.everest_to_extern("command_ack");

    SECTION("Disabled.enter publishes state=Disabled") {
        auto ctx = fx.make_ctx();
        Disabled s{*ctx};
        s.enter();
        REQUIRE(topic_recorded(fx.sink, state_topic));
        auto decoded = published_state(payload_for(fx.sink, state_topic));
        CHECK(decoded == StateId::Disabled);
    }

    SECTION("Disabled: Enable -> Unplugged") {
        auto ctx = fx.make_ctx();
        Disabled s{*ctx};
        auto result = s.feed(Event{EventKind::Enable});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Unplugged);
        CHECK(result.unhandled == false);
    }

    SECTION("Disabled: QueryState publishes state, no transition") {
        auto ctx = fx.make_ctx();
        Disabled s{*ctx};
        auto result = s.feed(Event{EventKind::QueryState});
        CHECK(result.new_state == nullptr);
        REQUIRE(topic_recorded(fx.sink, state_topic));
        auto decoded = published_state(payload_for(fx.sink, state_topic));
        CHECK(decoded == StateId::Disabled);
    }

    SECTION("Disabled: Disable is unhandled no-op") {
        auto ctx = fx.make_ctx();
        Disabled s{*ctx};
        auto result = s.feed(Event{EventKind::Disable});
        CHECK(result.new_state == nullptr);
        CHECK(result.unhandled == true);
    }

    SECTION("Disabled: peer events are unhandled silently") {
        auto ctx = fx.make_ctx();
        Disabled s{*ctx};
        auto result = s.feed(Event{EventKind::BspEvent});
        CHECK(result.new_state == nullptr);
        CHECK(result.unhandled == true);
    }

    SECTION("Unplugged.enter clears the live session and publishes Unplugged") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIso2);
        ctx->vars.last_fault = api::FaultReport{api::FaultType::Internal, std::nullopt, std::nullopt};
        Unplugged s{*ctx};
        s.enter();
        CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=A)"));
        CHECK(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=false)"));
        CHECK(contains_substr(fx.mocks.bsp.records, "enable(value=true)"));
        CHECK(contains_substr(fx.mocks.iso.records, "abort_charging()"));
        CHECK_FALSE(ctx->vars.selected());
        CHECK_FALSE(ctx->vars.last_fault.has_value());
        auto decoded = published_state(payload_for(fx.sink, state_topic));
        CHECK(decoded == StateId::Unplugged);
    }

    SECTION("Unplugged.enter clears slac_unmatched so it cannot leak across sessions") {
        auto ctx = fx.make_ctx();
        // A SLAC teardown latched in a prior session must not force a redundant
        // re-match on the first resume of the next session.
        ctx->vars.slac_unmatched = true;
        Unplugged s{*ctx};
        s.enter();
        CHECK_FALSE(ctx->vars.slac_unmatched);
    }

    SECTION("Unplugged: pilot A -> Plugged") {
        auto ctx = fx.make_ctx();
        Unplugged s{*ctx};
        auto result = s.feed(pilot_input(::types::board_support_common::Event::A));
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Plugged);
    }

    SECTION("Unplugged: Disable -> Disabled via transition_to_disabled") {
        auto ctx = fx.make_ctx();
        Unplugged s{*ctx};
        auto result = s.feed(Event{EventKind::Disable});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Disabled);
    }

    SECTION("Unplugged: QueryState publishes Unplugged, no transition") {
        auto ctx = fx.make_ctx();
        Unplugged s{*ctx};
        auto result = s.feed(Event{EventKind::QueryState});
        CHECK(result.new_state == nullptr);
        auto decoded = published_state(payload_for(fx.sink, state_topic));
        CHECK(decoded == StateId::Unplugged);
    }

    SECTION("Plugged.enter sets CP=B, power off and publishes Plugged") {
        auto ctx = fx.make_ctx();
        Plugged s{*ctx};
        s.enter();
        CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=B)"));
        CHECK(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=false)"));
        auto decoded = published_state(payload_for(fx.sink, state_topic));
        CHECK(decoded == StateId::Plugged);
    }

    SECTION("Plugged: latched AcIec applies AC params, stays in Plugged") {
        auto ctx = fx.make_ctx();
        ctx->pending_car = merge_patch(ctx->pending_car, api::CarProfilePatch{{{"protocols", {"IEC61851"}},
                                                                               {"services", {"AC"}},
                                                                               {"ac",
                                                                                {{"max_current_a", 20.0},
                                                                                 {"max_charge_power_w", 13800},
                                                                                 {"charging_current_a", 20.0},
                                                                                 {"phases", 1}}}}});
        Plugged s{*ctx};
        auto result = s.feed(Event{BeginSessionEvt{}});
        CHECK(result.new_state == nullptr);
        CHECK_FALSE(ctx->vars.session->selected);
        CHECK(ctx->vars.charging_current_a == 20);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_three_phases(three_phases=false)"));
    }

    SECTION("Plugged: no latched config synthesizes AcIec from cfg defaults") {
        auto ctx = fx.make_ctx();
        CHECK_FALSE(ctx->active_car);
        Plugged s{*ctx};
        auto result = s.feed(Event{BeginSessionEvt{}});
        CHECK(result.new_state == nullptr);
        CHECK_FALSE(ctx->vars.session->selected);
        CHECK(ctx->vars.charging_current_a == 16);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_three_phases(three_phases=true)"));
    }

    SECTION("Plugged: latched AcIso2 -> SlacMatching") {
        auto ctx = fx.make_ctx();
        ctx->pending_car = merge_patch(ctx->pending_car, car_patch("ISO15118_2", "AC"));
        Plugged s{*ctx};
        auto result = s.feed(Event{BeginSessionEvt{}});
        CHECK_FALSE(result.new_state);
        result = s.feed(Event{BspMeasurementPayload{5.0f, {}, {}}});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::SlacMatching);
        CHECK_FALSE(ctx->vars.session->selected);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_three_phases"));
    }

    SECTION("Plugged: latched DcIso2 -> SlacMatching, no AC params") {
        auto ctx = fx.make_ctx();
        ctx->pending_car = merge_patch(ctx->pending_car, car_patch("ISO15118_2", "DC"));
        Plugged s{*ctx};
        auto result = s.feed(Event{BeginSessionEvt{}});
        CHECK_FALSE(result.new_state);
        result = s.feed(Event{BspMeasurementPayload{5.0f, {}, {}}});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::SlacMatching);
        CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "set_ac_max_current"));
    }

    SECTION("Plugged: latched AcIsoD20 -> SlacMatching") {
        auto ctx = fx.make_ctx();
        ctx->pending_car = merge_patch(ctx->pending_car, car_patch("ISO15118_20", "AC"));
        Plugged s{*ctx};
        auto result = s.feed(Event{BeginSessionEvt{}});
        CHECK_FALSE(result.new_state);
        result = s.feed(Event{BspMeasurementPayload{5.0f, {}, {}}});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::SlacMatching);
        CHECK_FALSE(ctx->vars.session->selected);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_three_phases"));
    }

    SECTION("Plugged: latched config stashes payment on ctx.vars for V2GNegotiating") {
        auto ctx = fx.make_ctx();
        auto params = car_patch("ISO15118_2", "DC");
        params.edits["payment"] = {"Contract"};
        ctx->pending_car = merge_patch(ctx->pending_car, params);
        Plugged s{*ctx};
        auto result = s.feed(Event{BeginSessionEvt{}});
        CHECK_FALSE(result.new_state);
        result = s.feed(Event{BspMeasurementPayload{5.0f, {}, {}}});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::SlacMatching);
        CHECK(ctx->car().payment == std::vector<api::CarPayment>{api::CarPayment::Contract});
    }

    SECTION("Plugged: BspMeasurement selects basic AC when AcIec PWM in range") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        Plugged s{*ctx};
        Event ev{EventKind::BspMeasurement};
        BspMeasurementPayload m;
        m.cp_pwm_duty_cycle = 50;
        m.rcd_current_mA = std::nullopt;
        ev.payload = m;
        auto result = s.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::AcBasic);
        CHECK(ctx->vars.pwm_duty_cycle == 50);
    }

    SECTION("Plugged: BspMeasurement out-of-range PWM stays in Plugged") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        Plugged s{*ctx};
        Event ev{EventKind::BspMeasurement};
        BspMeasurementPayload m;
        m.cp_pwm_duty_cycle = 5;
        m.rcd_current_mA = std::nullopt;
        ev.payload = m;
        auto result = s.feed(ev);
        CHECK(result.new_state == nullptr);
        CHECK(ctx->vars.pwm_duty_cycle == 5);
    }

    SECTION("Plugged: BspMeasurement in PWM window in AC ISO starts matching, not charging") {
        // ISO modes must wait for V2G negotiation; the PWM-only path is
        // restricted to AcIec. AC ISO matches on nominal PWM, as EvManager does.
        const auto mode = GENERATE(api::ChargeMode::AcIso2, api::ChargeMode::AcIsoD20);
        auto ctx = fx.make_ctx();
        set_mode(*ctx, mode);
        Plugged s{*ctx};
        Event ev{EventKind::BspMeasurement};
        BspMeasurementPayload m;
        m.cp_pwm_duty_cycle = 50;
        m.rcd_current_mA = std::nullopt;
        ev.payload = m;
        auto result = s.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::SlacMatching);
        CHECK(ctx->vars.pwm_duty_cycle == 50);
    }

    SECTION("Plugged: BspMeasurement in PWM window in DC ISO does NOT transition") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        Plugged s{*ctx};
        Event ev{EventKind::BspMeasurement};
        BspMeasurementPayload m;
        m.cp_pwm_duty_cycle = 50;
        m.rcd_current_mA = std::nullopt;
        ev.payload = m;
        auto result = s.feed(ev);
        CHECK(result.new_state == nullptr);
        CHECK(ctx->vars.pwm_duty_cycle == 50);
    }

    SECTION("Plugged: BspEvent Disconnected -> Unplugged") {
        auto ctx = fx.make_ctx();
        Plugged s{*ctx};
        Event ev{EventKind::BspEvent};
        BspEventPayload p;
        p.bsp_event.event = ::types::board_support_common::Event::Disconnected;
        ev.payload = p;
        auto result = s.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Unplugged);
    }

    SECTION("Plugged: BspEvent non-Disconnected stays") {
        auto ctx = fx.make_ctx();
        Plugged s{*ctx};
        Event ev{EventKind::BspEvent};
        BspEventPayload p;
        p.bsp_event.event = ::types::board_support_common::Event::B;
        ev.payload = p;
        auto result = s.feed(ev);
        CHECK(result.new_state == nullptr);
        CHECK(result.unhandled == true);
    }

    SECTION("Plugged: InternalFault -> Faulted") {
        auto ctx = fx.make_ctx();
        Plugged s{*ctx};
        Event ev{EventKind::InternalFault};
        ev.payload = InternalFault{api::FaultType::Internal, std::nullopt};
        auto result = s.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Faulted);
        REQUIRE(ctx->vars.last_fault.has_value());
        CHECK(value_of(ctx->vars.last_fault).type == api::FaultType::Internal);
    }

    SECTION("Plugged: Disable -> Disabled") {
        auto ctx = fx.make_ctx();
        Plugged s{*ctx};
        auto result = s.feed(Event{EventKind::Disable});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Disabled);
    }

    SECTION("Plugged stops at CP B until unplug") {
        auto ctx = fx.make_ctx();
        Plugged plugged{*ctx};
        auto result = plugged.feed(Event{StopSessionCmd{}});
        REQUIRE(result.new_state);
        result.new_state->enter();
        CHECK(result.new_state->get_id() == StateId::Done);
        CHECK(ctx->vars.commanded_cp == ::types::ev_board_support::EvCpState::B);
    }

    SECTION("SlacMatching.enter triggers SLAC, arms the sampled deadline, publishes state") {
        auto ctx = fx.make_ctx();
        SlacMatching s{*ctx};
        s.enter();
        CHECK(contains_substr(fx.mocks.slac.records, "trigger_matching()"));
        CHECK(ctx->vars.slac_state == "MATCHING");
        CHECK(fx.timer.state_timer_arms == std::vector<std::chrono::milliseconds>{std::chrono::seconds{20}});
        auto decoded = published_state(payload_for(fx.sink, state_topic));
        CHECK(decoded == StateId::SlacMatching);
    }

    SECTION("SlacMatching: SlacState=MATCHED -> V2GNegotiating") {
        auto ctx = fx.make_ctx();
        SlacMatching s{*ctx};
        Event ev{EventKind::SlacState};
        ev.payload = SlacStatePayload{"MATCHED"};
        auto result = s.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::V2GNegotiating);
    }

    SECTION("SlacMatching: SlacState != MATCHED stays") {
        auto ctx = fx.make_ctx();
        SlacMatching s{*ctx};
        Event ev{EventKind::SlacState};
        ev.payload = SlacStatePayload{"MATCHING"};
        auto result = s.feed(ev);
        CHECK(result.new_state == nullptr);
    }

    SECTION("SlacMatching: SLAC that fails is triggered again, with no deadline") {
        for (const auto mode : {api::ChargeMode::AcIso2, api::ChargeMode::DcIso2}) {
            CAPTURE(static_cast<int>(mode));
            fx.mocks.slac.records.clear();
            auto ctx = fx.make_ctx();
            set_mode(*ctx, mode);
            SlacMatching s{*ctx};
            s.enter();
            const auto slac = [&](const char* state) { return s.feed(Event{SlacStatePayload{state}}).new_state; };
            const std::vector<std::string> trigger{"trigger_matching()"};
            const std::vector<std::string> retrigger{"trigger_matching()", "reset()", "trigger_matching()"};
            REQUIRE(fx.mocks.slac.records == trigger);
            // An UNMATCHED before the provider reported MATCHING is not a failed match.
            CHECK(slac("UNMATCHED") == nullptr);
            CHECK(fx.mocks.slac.records == trigger);
            CHECK(slac("MATCHING") == nullptr);
            CHECK(slac("UNMATCHED") == nullptr);
            CHECK(fx.mocks.slac.records == retrigger);
            // The reset's own UNMATCHED does not trigger again.
            CHECK(slac("UNMATCHED") == nullptr);
            CHECK(fx.mocks.slac.records == retrigger);

            CHECK(slac("MATCHING") == nullptr);
            auto matched = slac("MATCHED");
            REQUIRE(matched);
            CHECK(matched->get_id() == StateId::V2GNegotiating);
        }
    }

    SECTION("SlacMatching: no new match while the pilot is A, one when it returns") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIso2);
        SlacMatching s{*ctx};
        s.enter();
        const auto pilot = [&](types::board_support_common::Event e) {
            s.feed(Event{BspEventPayload{types::board_support_common::BspEvent{e}}});
        };
        s.feed(Event{SlacStatePayload{"MATCHING"}});
        pilot(types::board_support_common::Event::A);
        s.feed(Event{SlacStatePayload{"UNMATCHED"}});
        CHECK(fx.mocks.slac.records == std::vector<std::string>{"trigger_matching()"});
        pilot(types::board_support_common::Event::B);
        CHECK(fx.mocks.slac.records == std::vector<std::string>{"trigger_matching()", "reset()", "trigger_matching()"});
        pilot(types::board_support_common::Event::C);
        CHECK(fx.mocks.slac.records.size() == 3);
    }

    SECTION("V2GNegotiating.enter on iso_start_charging rejection: no pre-seed, "
            "InternalFault carries 'iso_start_charging rejected'") {
        auto ctx = fx.make_ctx();
        fx.mocks.iso.next_start_charging_result = false;
        set_mode(*ctx, api::ChargeMode::DcIso2);
        V2GNegotiating s{*ctx};
        s.enter();

        CHECK_FALSE(ctx->vars.last_fault.has_value());
        REQUIRE(fx.timer.enqueued_events.size() == 1);
        REQUIRE(kind_of(fx.timer.enqueued_events[0]) == EventKind::InternalFault);
        auto p = std::get<InternalFault>(fx.timer.enqueued_events[0].payload);
        CHECK(p.type == api::FaultType::Internal);
        REQUIRE(p.message.has_value());
        CHECK(value_of(p.message) == "iso_start_charging rejected");
    }

    // EvManager's stop replaces the queued iso_wait_slac_matched with
    // iso_stop_charging: power off and PLUGGED_IN, which is CP B
    // (car_simulation.cpp:40-44, 610-616).
    SECTION("SlacMatching: StopSession releases to Done and holds there") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIso2);
        SlacMatching s{*ctx};
        s.enter();
        fx.mocks.bsp.records.clear();
        fx.mocks.iso.records.clear();
        auto result = s.feed(Event{EventKind::StopSession});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Done);
        CHECK(fx.mocks.iso.records == std::vector<std::string>{"stop_charging()"});
        result.new_state->enter();
        CHECK(fx.mocks.bsp.records ==
              std::vector<std::string>{"allow_power_on(value=false)", "set_cp_state(cp_state=B)"});
        CHECK_FALSE(ctx->vars.selected());
    }

    SECTION("SlacMatching: StopSession during the MCS wake pulse drops C") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIsoD20);
        ctx->pending_car.inlet = api::CarInlet::MCS;
        ctx->pending_car.services = {api::CarService::MCS};
        ensure_session(*ctx).selected =
            api::Selected{api::CarProtocol::ISO15118_20, api::CarService::MCS, api::CarPayment::EIM};
        SlacMatching s{*ctx};
        s.enter();
        REQUIRE_FALSE(fx.mocks.bsp.records.empty());
        REQUIRE(fx.mocks.bsp.records.back() == "set_cp_state(cp_state=C)");
        fx.mocks.bsp.records.clear();
        auto result = s.feed(Event{EventKind::StopSession});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Done);
        result.new_state->enter();
        CHECK(fx.mocks.bsp.records ==
              std::vector<std::string>{"allow_power_on(value=false)", "set_cp_state(cp_state=B)"});
        CHECK(fx.mocks.slac.records == std::vector<std::string>{"reset()"});
    }

    SECTION("SlacMatching: BspEvent Disconnected -> Unplugged") {
        auto ctx = fx.make_ctx();
        SlacMatching s{*ctx};
        Event ev{EventKind::BspEvent};
        BspEventPayload p;
        p.bsp_event.event = ::types::board_support_common::Event::Disconnected;
        ev.payload = p;
        auto result = s.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Unplugged);
    }

    SECTION("SlacMatching: InternalFault -> Faulted") {
        auto ctx = fx.make_ctx();
        SlacMatching s{*ctx};
        Event ev{EventKind::InternalFault};
        ev.payload = InternalFault{api::FaultType::Internal, "diagnostic"};
        auto result = s.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Faulted);
    }

    SECTION("SlacMatching: Disable -> Disabled") {
        auto ctx = fx.make_ctx();
        SlacMatching s{*ctx};
        auto result = s.feed(Event{EventKind::Disable});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Disabled);
    }

    SECTION("SlacMatching: QueryState publishes SlacMatching") {
        auto ctx = fx.make_ctx();
        SlacMatching s{*ctx};
        // clear sink so we don't pick up the enter() publication
        fx.sink.clear();
        auto result = s.feed(Event{EventKind::QueryState});
        CHECK(result.new_state == nullptr);
        auto decoded = published_state(payload_for(fx.sink, state_topic));
        CHECK(decoded == StateId::SlacMatching);
    }

    SECTION("V2GNegotiating.enter starts ISO charging when charge_mode set, arms no deadline") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIso2);
        ctx->vars.three_phases = true;
        V2GNegotiating s{*ctx};
        s.enter();
        CHECK(contains_substr(fx.mocks.iso.records, "start_charging"));
        // The ISO 15118 session times each step and always ends with IsoV2GFinished.
        CHECK(fx.timer.state_timer_arms.empty());
        auto decoded = published_state(payload_for(fx.sink, state_topic));
        CHECK(decoded == StateId::V2GNegotiating);
    }

    SECTION("V2GNegotiating.enter forwards ctx.vars.payment=Contract to iso_start_charging") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ctx->pending_car.payment = {api::CarPayment::Contract};
        V2GNegotiating s{*ctx};
        s.enter();
        CHECK(contains_substr(fx.mocks.iso.records, "payment=Contract"));
    }

    SECTION("V2GNegotiating.enter forwards ctx.vars.payment=ExternalPayment to iso_start_charging") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ctx->pending_car.payment = {api::CarPayment::EIM};
        CHECK(ctx->car().payment == std::vector<api::CarPayment>{api::CarPayment::EIM});
        V2GNegotiating s{*ctx};
        s.enter();
        CHECK(contains_substr(fx.mocks.iso.records, "payment=ExternalPayment"));
    }

    SECTION("V2GNegotiating.enter with unset payment defaults to ExternalPayment") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ctx->pending_car.payment = {api::CarPayment::EIM};
        V2GNegotiating s{*ctx};
        s.enter();
        CHECK(contains_substr(fx.mocks.iso.records, "payment=ExternalPayment"));
    }

    SECTION("V2GNegotiating.enter with no charge_mode faults instead of waiting") {
        auto ctx = fx.make_ctx();
        clear_session(*ctx);
        V2GNegotiating s{*ctx};
        s.enter();
        CHECK_FALSE(contains_substr(fx.mocks.iso.records, "start_charging"));
        CHECK(fx.timer.state_timer_arms.empty());
        REQUIRE(fx.timer.enqueued_events.size() == 1);
        CHECK(kind_of(fx.timer.enqueued_events[0]) == EventKind::InternalFault);
    }

    SECTION("V2GNegotiating: AC PowerDelivery Start sent -> Charging") {
        // AC ISO has no dc_power_on milestone, so ev_power_ready is the
        // charge-loop entry gate. Mirrors EvManager's AC path.
        const auto mode = GENERATE(api::ChargeMode::AcIso2, api::ChargeMode::AcIsoD20);
        auto ctx = fx.make_ctx();
        set_mode(*ctx, mode);
        V2GNegotiating s{*ctx};
        REQUIRE_FALSE(s.feed(Event{IsoNegotiationEvt{IsoMilestone::PowerReady}}).new_state);
        auto result = s.feed(Event{IsoNegotiationEvt{IsoMilestone::PowerDeliveryStartSent}});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Charging);
    }

    SECTION("V2GNegotiating: IsoPowerReady in a DC mode asserts CP=C and STAYS (not Charging)") {
        // DC ISO splits the charge-loop entry into two milestones, mirroring
        // EvManager: ev_power_ready (ISO_POWER_READY) asserts CP=C and holds
        // through CableCheck/PreCharge; only dc_power_on enters Charging.
        // Transitioning to Charging here is premature -- it signals "Charging"
        // while the SECC is still entering CableCheck and pausing then drops
        // CP to B mid-CableCheck, killing the PSU.
        // DcIsoD20 also publishes dc_power_on (iso15118_20_states.py DCPreCharge),
        // so it follows the same two-milestone gate as DcIso2.
        const auto mode = GENERATE(api::ChargeMode::DcIso2, api::ChargeMode::DcIsoD20);
        auto ctx = fx.make_ctx();
        set_mode(*ctx, mode);
        V2GNegotiating s{*ctx};
        auto result = s.feed(Event{EventKind::IsoNegotiation});
        CHECK(result.unhandled == false);
        CHECK(result.new_state == nullptr);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=C)"));
        CHECK(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=true)"));
    }

    SECTION("V2GNegotiating: IsoDcPowerOn in a DC mode -> Charging") {
        const auto mode = GENERATE(api::ChargeMode::DcIso2, api::ChargeMode::DcIsoD20);
        auto ctx = fx.make_ctx();
        set_mode(*ctx, mode);
        V2GNegotiating s{*ctx};
        REQUIRE_FALSE(s.feed(Event{IsoNegotiationEvt{IsoMilestone::PowerReady}}).new_state);
        auto result = s.feed(Event{EventKind::IsoDcPowerOn});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Charging);
    }

    SECTION("V2GNegotiating: IsoStopFromCharger -> Stopping") {
        auto ctx = fx.make_ctx();
        V2GNegotiating s{*ctx};
        auto result = s.feed(Event{EventKind::IsoStopFromCharger});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Stopping);
    }

    SECTION("V2GNegotiating: StateDeadline while waiting for the resume PWM -> Faulted (V2GTimeout)") {
        auto ctx = fx.make_ctx();
        ctx->vars.resume_awaiting_pwm = true;
        V2GNegotiating s{*ctx};
        auto result = s.feed(Event{EventKind::StateDeadline});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Faulted);
        REQUIRE(ctx->vars.last_fault.has_value());
        CHECK(value_of(ctx->vars.last_fault).type == api::FaultType::V2GTimeout);
        REQUIRE(value_of(ctx->vars.last_fault).message.has_value());
        CHECK(value_of(value_of(ctx->vars.last_fault).message) == "no PWM to resume the session");
    }

    SECTION("V2GNegotiating: StateDeadline once the session is started is ignored") {
        auto ctx = fx.make_ctx();
        V2GNegotiating s{*ctx};
        auto result = s.feed(Event{EventKind::StateDeadline});
        CHECK(result.new_state == nullptr);
    }

    SECTION("V2GNegotiating: BspEvent Disconnected -> Unplugged") {
        auto ctx = fx.make_ctx();
        V2GNegotiating s{*ctx};
        Event ev{EventKind::BspEvent};
        BspEventPayload p;
        p.bsp_event.event = ::types::board_support_common::Event::Disconnected;
        ev.payload = p;
        auto result = s.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Unplugged);
    }

    SECTION("V2GNegotiating: InternalFault -> Faulted") {
        auto ctx = fx.make_ctx();
        V2GNegotiating s{*ctx};
        Event ev{EventKind::InternalFault};
        ev.payload = InternalFault{api::FaultType::Internal, std::nullopt};
        auto result = s.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Faulted);
    }

    SECTION("V2GNegotiating: Disable -> Disabled") {
        auto ctx = fx.make_ctx();
        V2GNegotiating s{*ctx};
        auto result = s.feed(Event{EventKind::Disable});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Disabled);
    }

    SECTION("V2GNegotiating: StopSession ends a live session through Stopping") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ctx->vars.iso_session_active = true;
        V2GNegotiating s{*ctx};
        auto result = s.feed(Event{EventKind::StopSession});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Stopping);
        result.new_state->enter();
        CHECK(fx.mocks.iso.records.back() == "stop_charging()");
    }

    SECTION("V2GNegotiating: StopSession after a DC power ready drops power and CP at once") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ctx->vars.iso_session_active = true;
        V2GNegotiating s{*ctx};
        s.feed(Event{EventKind::IsoNegotiation});
        REQUIRE_FALSE(fx.mocks.bsp.records.empty());
        REQUIRE(fx.mocks.bsp.records.back() == "allow_power_on(value=true)");
        fx.mocks.bsp.records.clear();
        auto result = s.feed(Event{EventKind::StopSession});
        REQUIRE(result.new_state);
        CHECK(fx.mocks.bsp.records ==
              std::vector<std::string>{"allow_power_on(value=false)", "set_cp_state(cp_state=B)"});
    }

    SECTION("V2GNegotiating: StopSession with no session started ends in Plugged") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ctx->vars.resume_awaiting_pwm = true;
        V2GNegotiating s{*ctx};
        auto result = s.feed(Event{EventKind::StopSession});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Done);
        CHECK(fx.mocks.iso.records == std::vector<std::string>{"stop_charging()"});
        CHECK_FALSE(ctx->vars.resume_awaiting_pwm);
    }
}

// EvManager takes a stop at any time (car_simulatorImpl.cpp:128-136); its
// iso_stop_charging (car_simulation.cpp:610-616) stops the peer and drops
// power and CP, so neither a pause nor a BCB toggle refuses a stop.
TEST_CASE("EvController StopSession in Paused and BcbToggling", "[evctl][group2][stop_paused]") {
    TestFixture fx;
    const bool paused = GENERATE(true, false);
    CAPTURE(paused);
    const auto make = [paused](FsmContext& ctx) -> std::unique_ptr<StateBase> {
        if (paused) {
            return std::make_unique<Paused>(ctx);
        }
        return std::make_unique<BcbToggling>(ctx);
    };

    SECTION("a live session ends through Stopping") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ctx->vars.iso_session_active = true;
        auto s = make(*ctx);
        fx.mocks.bsp.records.clear();
        auto result = s->feed(Event{EventKind::StopSession});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Stopping);
        CHECK(fx.mocks.bsp.records ==
              std::vector<std::string>{"allow_power_on(value=false)", "set_cp_state(cp_state=B)"});
    }

    SECTION("with no session the peer is stopped and the EV holds in Done") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIsoD20);
        auto s = make(*ctx);
        fx.mocks.iso.records.clear();
        fx.mocks.bsp.records.clear();
        auto result = s->feed(Event{EventKind::StopSession});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Done);
        CHECK(fx.mocks.iso.records == std::vector<std::string>{"stop_charging()"});
        result.new_state->enter();
        CHECK(fx.mocks.bsp.records ==
              std::vector<std::string>{"allow_power_on(value=false)", "set_cp_state(cp_state=B)"});
    }
}

TEST_CASE("EvController group2 transitions", "[evctl][group2]") {
    TestFixture fx;
    const auto state_topic = fx.topics.everest_to_extern("state");
    const auto ack_topic = fx.topics.everest_to_extern("command_ack");
    const auto fault_topic = fx.topics.everest_to_extern("fault");

    SECTION("Charging.enter sets CP=C, power on, arms tick, publishes Charging") {
        auto ctx = fx.make_ctx();
        Charging s{*ctx};
        s.enter();
        CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=C)"));
        CHECK(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=true)"));
        REQUIRE_FALSE(fx.timer.tick_arms.empty());
        CHECK(fx.timer.tick_arms.back() == ctx->cfg.tick_interval_ms);
        auto decoded = published_state(payload_for(fx.sink, state_topic));
        CHECK(decoded == StateId::Charging);
    }

    SECTION("Charging.leave disarms tick and cancels state timer") {
        auto ctx = fx.make_ctx();
        Charging s{*ctx};
        s.enter();
        fx.timer.clear();
        s.leave();
        CHECK(fx.timer.tick_disarms == 1);
        CHECK(fx.timer.state_timer_cancels == 1);
    }

    SECTION("Charging: StopSession in AcIec -> Plugged") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        Charging s{*ctx};
        auto result = s.feed(Event{EventKind::StopSession});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Done);
    }

    SECTION("Charging: StopSession in an ISO mode -> Stopping") {
        const auto mode = GENERATE(api::ChargeMode::AcIso2, api::ChargeMode::DcIso2);
        auto ctx = fx.make_ctx();
        set_mode(*ctx, mode);
        ctx->vars.iso_session_active = true;
        Charging s{*ctx};
        auto result = s.feed(Event{EventKind::StopSession});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Stopping);
    }

    SECTION("Charging: IsoV2GFinished -> Plugged at once with power off and CP B, then a restart") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        Charging s{*ctx};
        s.enter();
        fx.mocks.slac.clear();
        auto result = s.feed(Event{IsoV2GFinishedEvt{}});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Plugged);
        s.leave();
        result.new_state->enter();
        CHECK(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=false)"));
        CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=B)"));
        CHECK(fx.mocks.slac.records == std::vector<std::string>{"reset()"});
    }

    SECTION("Charging: PauseSession -> Paused") {
        auto ctx = fx.make_ctx();
        Charging s{*ctx};
        auto result = s.feed(Event{EventKind::PauseSession});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Paused);
    }

    SECTION("Charging: SetChargingCurrent in AcIec applies AC params") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        power_flowing(*ctx);
        ctx->vars.pwm_duty_cycle = 5;
        Charging s{*ctx};
        Event ev{EventKind::SetChargingCurrent};
        ev.payload = api::SetChargingCurrentParams{12.5f, false};
        auto result = s.feed(ev);
        CHECK(result.new_state == nullptr);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_ac_max_current(current=12.5)"));
        CHECK(contains_substr(fx.mocks.bsp.records, "set_three_phases(three_phases=false)"));
    }

    SECTION("Charging: SetChargingCurrent without ramp_ms applies instantly") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        ctx->vars.charging_current_a = 6.0f;
        power_flowing(*ctx);
        ctx->vars.pwm_duty_cycle = 5;
        Charging s{*ctx};
        Event ev{EventKind::SetChargingCurrent};
        ev.payload = api::SetChargingCurrentParams{20.0f, true, std::nullopt};
        auto result = s.feed(ev);
        CHECK(result.new_state == nullptr);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_ac_max_current(current=16)"));
        CHECK(contains_substr(fx.mocks.bsp.records, "set_three_phases(three_phases=true)"));
        CHECK_FALSE(ctx->vars.active_ramp.has_value());
        CHECK(ctx->vars.charging_current_a == 20.0f);
    }

    SECTION("Charging: SetChargingCurrent with ramp_ms captures ActiveRamp and defers BSP apply") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        ctx->vars.charging_current_a = 6.0f;
        ctx->vars.three_phases = true;
        power_flowing(*ctx);
        ctx->vars.pwm_duty_cycle = 5;
        Charging s{*ctx};
        Event ev{EventKind::SetChargingCurrent};
        ev.payload = api::SetChargingCurrentParams{16.0f, false, 2000};
        auto result = s.feed(ev);
        CHECK(result.new_state == nullptr);
        CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "set_ac_max_current"));
        CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "set_three_phases"));
        REQUIRE(ctx->vars.active_ramp.has_value());
        const auto& r = value_of(ctx->vars.active_ramp);
        CHECK(r.start_a == 6.0f);
        CHECK(r.target_a == 16.0f);
        CHECK(r.three_phases == false);
        CHECK(r.end_at - r.start_at == std::chrono::milliseconds{2000});
    }

    SECTION("Charging: SetChargingCurrent with ramp_ms=0 applies instantly") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        power_flowing(*ctx);
        ctx->vars.pwm_duty_cycle = 5;
        Charging s{*ctx};
        Event ev{EventKind::SetChargingCurrent};
        ev.payload = api::SetChargingCurrentParams{8.0f, true, 0};
        auto result = s.feed(ev);
        CHECK(result.new_state == nullptr);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_ac_max_current(current=8)"));
        CHECK_FALSE(ctx->vars.active_ramp.has_value());
    }

    SECTION("Charging::leave clears active_ramp") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        Charging s{*ctx};
        s.enter();
        ActiveRamp r;
        r.start_a = 6.0f;
        r.target_a = 16.0f;
        r.three_phases = true;
        r.start_at = std::chrono::steady_clock::now();
        r.end_at = r.start_at + std::chrono::milliseconds{2000};
        ctx->vars.active_ramp = r;
        s.leave();
        CHECK_FALSE(ctx->vars.active_ramp.has_value());
    }

    SECTION("Charging: SetChargingCurrent in DcIso2 rejected with DC reason") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        Charging s{*ctx};
        Event ev{EventKind::SetChargingCurrent};
        ev.payload = api::SetChargingCurrentParams{20.0f, true};
        auto result = s.feed(ev);
        CHECK(result.new_state == nullptr);
        auto ack = api::deserialize<api::CommandAck>(payload_for(fx.sink, ack_topic));
        CHECK(ack.command == "set_charging_current");
        REQUIRE(ack.reason.has_value());
        CHECK(value_of(ack.reason) == "set_charging_current not supported in DC/ISO-20 mode");
    }

    SECTION("Charging: IsoStopFromCharger -> Stopping") {
        auto ctx = fx.make_ctx();
        Charging s{*ctx};
        auto result = s.feed(Event{EventKind::IsoStopFromCharger});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Stopping);
    }

    SECTION("Charging: IsoPauseFromCharger -> Paused") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIsoD20);
        Charging s{*ctx};
        auto result = s.feed(Event{EventKind::IsoPauseFromCharger});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Paused);
    }

    SECTION("Charging: BspMeasurement out-of-window (PWM<=7) in AcIec -> ChargingPwmPaused") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        Charging s{*ctx};
        Event ev{EventKind::BspMeasurement};
        BspMeasurementPayload m;
        m.cp_pwm_duty_cycle = 5;
        m.rcd_current_mA = std::nullopt;
        ev.payload = m;
        auto result = s.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::ChargingPwmPaused);
        CHECK(ctx->vars.pwm_duty_cycle == 5);
    }

    SECTION("Charging: BspMeasurement out-of-window (PWM>=97) in AcIec -> ChargingPwmPaused") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        Charging s{*ctx};
        Event ev{EventKind::BspMeasurement};
        BspMeasurementPayload m;
        m.cp_pwm_duty_cycle = 98;
        m.rcd_current_mA = std::nullopt;
        ev.payload = m;
        auto result = s.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::ChargingPwmPaused);
    }

    SECTION("Charging: BspMeasurement in-window stays in Charging") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        Charging s{*ctx};
        Event ev{EventKind::BspMeasurement};
        BspMeasurementPayload m;
        m.cp_pwm_duty_cycle = 50;
        m.rcd_current_mA = std::nullopt;
        ev.payload = m;
        auto result = s.feed(ev);
        CHECK(result.new_state == nullptr);
        CHECK(ctx->vars.pwm_duty_cycle == 50);
    }

    SECTION("Charging: BspMeasurement out-of-window in DcIso2 stays in Charging") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        Charging s{*ctx};
        Event ev{EventKind::BspMeasurement};
        BspMeasurementPayload m;
        m.cp_pwm_duty_cycle = 5;
        m.rcd_current_mA = std::nullopt;
        ev.payload = m;
        auto result = s.feed(ev);
        CHECK(result.new_state == nullptr);
    }

    // EvManager's ISO_CHARGING_REGULATED holds C whatever the PWM
    // (car_simulation.cpp:87-91), so a short PWM gap keeps the ISO session.
    SECTION("Charging: AC ISO holds C whatever the PWM") {
        for (const auto mode : {api::ChargeMode::AcIso2, api::ChargeMode::AcIsoD20}) {
            CAPTURE(static_cast<int>(mode));
            fx.mocks.bsp.records.clear();
            auto ctx = fx.make_ctx();
            set_mode(*ctx, mode);
            Charging s{*ctx};
            for (const float duty : {5.0f, 100.0f, 0.0f, 3.0f, 5.0f, 97.0f, 50.0f}) {
                CAPTURE(duty);
                BspMeasurementPayload m;
                m.cp_pwm_duty_cycle = duty;
                CHECK(s.feed(Event{m}).new_state == nullptr);
            }
            CHECK(fx.mocks.bsp.records.empty());
        }
    }

    SECTION("Charging: BspEvent Disconnected -> Unplugged") {
        auto ctx = fx.make_ctx();
        Charging s{*ctx};
        Event ev{EventKind::BspEvent};
        BspEventPayload p;
        p.bsp_event.event = ::types::board_support_common::Event::Disconnected;
        ev.payload = p;
        auto result = s.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Unplugged);
    }

    SECTION("Charging: InternalFault -> Faulted") {
        auto ctx = fx.make_ctx();
        Charging s{*ctx};
        Event ev{EventKind::InternalFault};
        ev.payload = InternalFault{api::FaultType::Internal, std::nullopt};
        auto result = s.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Faulted);
    }

    SECTION("Charging: Disable -> Disabled") {
        auto ctx = fx.make_ctx();
        Charging s{*ctx};
        auto result = s.feed(Event{EventKind::Disable});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Disabled);
    }

    SECTION("Charging: QueryState publishes Charging without transition") {
        auto ctx = fx.make_ctx();
        Charging s{*ctx};
        fx.sink.clear();
        auto result = s.feed(Event{EventKind::QueryState});
        CHECK(result.new_state == nullptr);
        auto decoded = published_state(payload_for(fx.sink, state_topic));
        CHECK(decoded == StateId::Charging);
    }

    SECTION("Charging: DC present-current / present-voltage are var-only no-ops, no Fault") {
        // DC charging lives in Charging, and the SECC streams
        // dc_evse_present_current / dc_evse_present_voltage straight through the
        // dispatch loop (EvCtlRuntime feeds them via feed_with_fault_isolation).
        // These carry a DcEvsePresentCurrentPayload / DcEvsePresentVoltagePayload,
        // not an IsoAcMaxCurrentEvt: the Charging handler must treat both as pure
        // no-ops and never std::get the wrong variant alternative. A wrong-arm
        // grouping throws std::bad_variant_access, which the loop converts into a
        // forced internal Fault -- the regression this guards against.
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        std::unique_ptr<fsm::v2::FSM<StateBase>> fsm =
            std::make_unique<fsm::v2::FSM<StateBase>>(std::make_unique<Charging>(*ctx));
        REQUIRE(fsm->get_current_state_id() == StateId::Charging);

        Event present_current{DcEvsePresentCurrentPayload{125.0}};
        REQUIRE_NOTHROW(feed_with_fault_isolation(fsm, *ctx, present_current));
        CHECK(fsm->get_current_state_id() == StateId::Charging);
        CHECK(fsm->get_current_state_id() != StateId::Faulted);

        Event present_voltage{DcEvsePresentVoltagePayload{400.0}};
        REQUIRE_NOTHROW(feed_with_fault_isolation(fsm, *ctx, present_voltage));
        CHECK(fsm->get_current_state_id() == StateId::Charging);
        CHECK(fsm->get_current_state_id() != StateId::Faulted);

        CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "set_ac_max_current"));
    }

    // Release CP before WeldingDetectionReq, which ISO 15118-2
    // [V2G2-920]..[V2G2-922] requires the SECC to receive in B.
    SECTION("Paused: an accepted PowerDelivery(Stop) drops CP to B") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ctx->vars.iso_session_active = true;
        Paused s{*ctx};
        s.enter();
        CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=B)"));

        auto result = s.feed(Event{IsoPowerDeliveryStoppedEvt{}});
        CHECK_FALSE(result.new_state);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=B)"));
    }

    SECTION("ChargingPwmPaused.enter sets CP=B, power off, publishes state") {
        auto ctx = fx.make_ctx();
        ChargingPwmPaused s{*ctx};
        s.enter();
        CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=B)"));
        CHECK(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=false)"));
        CHECK(fx.timer.state_timer_arms.empty());
        auto decoded = published_state(payload_for(fx.sink, state_topic));
        CHECK(decoded == StateId::ChargingPwmPaused);
    }

    SECTION("ChargingPwmPaused: BspMeasurement in-window -> Charging") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        ChargingPwmPaused s{*ctx};
        Event ev{EventKind::BspMeasurement};
        BspMeasurementPayload m;
        m.cp_pwm_duty_cycle = 50;
        m.rcd_current_mA = std::nullopt;
        ev.payload = m;
        auto result = s.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Charging);
        CHECK(ctx->vars.pwm_duty_cycle == 50);
    }

    SECTION("ChargingPwmPaused: BspMeasurement still out-of-window stays") {
        auto ctx = fx.make_ctx();
        ChargingPwmPaused s{*ctx};
        Event ev{EventKind::BspMeasurement};
        BspMeasurementPayload m;
        m.cp_pwm_duty_cycle = 5;
        m.rcd_current_mA = std::nullopt;
        ev.payload = m;
        auto result = s.feed(ev);
        CHECK(result.new_state == nullptr);
    }

    SECTION("ChargingPwmPaused: BspEvent Disconnected -> Unplugged") {
        auto ctx = fx.make_ctx();
        ChargingPwmPaused s{*ctx};
        Event ev{EventKind::BspEvent};
        BspEventPayload p;
        p.bsp_event.event = ::types::board_support_common::Event::Disconnected;
        ev.payload = p;
        auto result = s.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Unplugged);
    }

    SECTION("ChargingPwmPaused: StopSession -> Done (basic AC)") {
        auto ctx = fx.make_ctx();
        ChargingPwmPaused s{*ctx};
        auto result = s.feed(Event{EventKind::StopSession});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Done);
    }

    SECTION("ChargingPwmPaused rejects commands while waiting for PWM") {
        auto ctx = fx.make_ctx();
        ChargingPwmPaused s{*ctx};
        auto result = s.feed(Event{EventKind::PauseSession});
        CHECK(result.new_state == nullptr);
        auto ack = api::deserialize<api::CommandAck>(payload_for(fx.sink, ack_topic));
        REQUIRE(ack.reason.has_value());
        CHECK(value_of(ack.reason) == "waiting for PWM");
    }

    SECTION("ChargingPwmPaused: InternalFault -> Faulted") {
        auto ctx = fx.make_ctx();
        ChargingPwmPaused s{*ctx};
        Event ev{EventKind::InternalFault};
        ev.payload = InternalFault{api::FaultType::Internal, "diagnostic"};
        auto result = s.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Faulted);
    }

    SECTION("ChargingPwmPaused: Disable -> Disabled") {
        auto ctx = fx.make_ctx();
        ChargingPwmPaused s{*ctx};
        auto result = s.feed(Event{EventKind::Disable});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Disabled);
    }

    SECTION("ChargingPwmPaused: QueryState publishes state") {
        auto ctx = fx.make_ctx();
        ChargingPwmPaused s{*ctx};
        fx.sink.clear();
        auto result = s.feed(Event{EventKind::QueryState});
        CHECK(result.new_state == nullptr);
        auto decoded = published_state(payload_for(fx.sink, state_topic));
        CHECK(decoded == StateId::ChargingPwmPaused);
    }

    SECTION("Paused.enter sets CP=B, power off, calls iso_pause, arms 1h timer") {
        auto ctx = fx.make_ctx();
        Paused s{*ctx};
        s.enter();
        CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=B)"));
        CHECK(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=false)"));
        CHECK(contains_substr(fx.mocks.iso.records, "pause_charging()"));
        REQUIRE_FALSE(fx.timer.state_timer_arms.empty());
        CHECK(fx.timer.state_timer_arms.back() == std::chrono::hours(1));
        auto decoded = published_state(payload_for(fx.sink, state_topic));
        CHECK(decoded == StateId::Paused);
    }

    SECTION("Paused: ResumeSession seeds bcb_remaining=6 and -> BcbToggling") {
        auto ctx = fx.make_ctx();
        Paused s{*ctx};
        auto result = s.feed(Event{EventKind::ResumeSession});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::BcbToggling);
        CHECK(ctx->vars.bcb_remaining == 6);
    }

    SECTION("Paused: StateDeadline -> Stopping") {
        auto ctx = fx.make_ctx();
        Paused s{*ctx};
        auto result = s.feed(Event{EventKind::StateDeadline});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Stopping);
    }

    SECTION("Paused: BspEvent Disconnected -> Unplugged") {
        auto ctx = fx.make_ctx();
        Paused s{*ctx};
        Event ev{EventKind::BspEvent};
        BspEventPayload p;
        p.bsp_event.event = ::types::board_support_common::Event::Disconnected;
        ev.payload = p;
        auto result = s.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Unplugged);
    }

    SECTION("Paused: InternalFault -> Faulted") {
        auto ctx = fx.make_ctx();
        Paused s{*ctx};
        Event ev{EventKind::InternalFault};
        ev.payload = InternalFault{api::FaultType::Internal, std::nullopt};
        auto result = s.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Faulted);
    }

    SECTION("Paused: Disable -> Disabled") {
        auto ctx = fx.make_ctx();
        Paused s{*ctx};
        auto result = s.feed(Event{EventKind::Disable});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Disabled);
    }

    SECTION("Paused: QueryState publishes Paused") {
        auto ctx = fx.make_ctx();
        Paused s{*ctx};
        fx.sink.clear();
        auto result = s.feed(Event{EventKind::QueryState});
        CHECK(result.new_state == nullptr);
        auto decoded = published_state(payload_for(fx.sink, state_topic));
        CHECK(decoded == StateId::Paused);
    }

    SECTION("Stopping.enter calls iso_stop, power off, CP=B, arms 10s timer") {
        auto ctx = fx.make_ctx();
        Stopping s{*ctx};
        s.enter();
        CHECK(contains_substr(fx.mocks.iso.records, "stop_charging()"));
        CHECK(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=false)"));
        CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=B)"));
        REQUIRE_FALSE(fx.timer.state_timer_arms.empty());
        CHECK(fx.timer.state_timer_arms.back() == std::chrono::seconds(10));
        auto decoded = published_state(payload_for(fx.sink, state_topic));
        CHECK(decoded == StateId::Stopping);
    }

    SECTION("Stopping: IsoV2GFinished -> Plugged (session over, EV still plugged)") {
        auto ctx = fx.make_ctx();
        Stopping s{*ctx};
        auto result = s.feed(Event{EventKind::IsoV2GFinished});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Done);
    }

    SECTION("Stopping: StateDeadline -> Plugged (forced)") {
        auto ctx = fx.make_ctx();
        Stopping s{*ctx};
        auto result = s.feed(Event{EventKind::StateDeadline});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Done);
    }

    SECTION("Stopping: BspEvent Disconnected -> Unplugged") {
        auto ctx = fx.make_ctx();
        Stopping s{*ctx};
        Event ev{EventKind::BspEvent};
        BspEventPayload p;
        p.bsp_event.event = ::types::board_support_common::Event::Disconnected;
        ev.payload = p;
        auto result = s.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Unplugged);
    }

    SECTION("Stopping: InternalFault -> Faulted") {
        auto ctx = fx.make_ctx();
        Stopping s{*ctx};
        Event ev{EventKind::InternalFault};
        ev.payload = InternalFault{api::FaultType::V2GTimeout, std::nullopt};
        auto result = s.feed(ev);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Faulted);
    }

    SECTION("Stopping: Disable -> Disabled") {
        auto ctx = fx.make_ctx();
        Stopping s{*ctx};
        auto result = s.feed(Event{EventKind::Disable});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Disabled);
    }

    SECTION("Stopping: QueryState publishes Stopping") {
        auto ctx = fx.make_ctx();
        Stopping s{*ctx};
        fx.sink.clear();
        auto result = s.feed(Event{EventKind::QueryState});
        CHECK(result.new_state == nullptr);
        auto decoded = published_state(payload_for(fx.sink, state_topic));
        CHECK(decoded == StateId::Stopping);
    }

    SECTION("Faulted.enter with V2GTimeout makes no fault-specific BSP call but still drops power and C") {
        auto ctx = fx.make_ctx();
        ctx->set_cp(::types::ev_board_support::EvCpState::C);
        ctx->vars.last_fault = api::FaultReport{api::FaultType::V2GTimeout, std::nullopt, std::nullopt};
        Faulted s{*ctx};
        s.enter();
        // A software fault has no BSP fault to assert, but the fault still ends the session:
        // power permission and a held C go away whatever the type.
        CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "diode_fail"));
        CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "set_rcd_error"));
        CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=B)"));
        CHECK(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=false)"));
        REQUIRE(topic_recorded(fx.sink, fault_topic));
    }

    SECTION("Faulted.enter with Internal makes no fault-specific BSP call but still drops power and C") {
        auto ctx = fx.make_ctx();
        ctx->set_cp(::types::ev_board_support::EvCpState::C);
        ctx->vars.last_fault = api::FaultReport{api::FaultType::Internal, std::nullopt, std::nullopt};
        Faulted s{*ctx};
        s.enter();
        // A software fault has no BSP fault to assert, but the fault still ends the session:
        // power permission and a held C go away whatever the type.
        CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "diode_fail"));
        CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "set_rcd_error"));
        CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=B)"));
        CHECK(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=false)"));
    }

    SECTION("Faulted.enter without a held C or D commands no CP") {
        auto ctx = fx.make_ctx();
        ctx->set_cp(::types::ev_board_support::EvCpState::B);
        fx.mocks.bsp.records.clear();
        ctx->vars.last_fault = api::FaultReport{api::FaultType::Internal, std::nullopt, std::nullopt};
        Faulted s{*ctx};
        s.enter();
        CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "set_cp_state"));
        CHECK(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=false)"));
    }

    SECTION("Faulted.enter without last_fault emits Internal fault+state Faulted") {
        auto ctx = fx.make_ctx();
        ctx->vars.last_fault.reset();
        Faulted s{*ctx};
        s.enter();
        REQUIRE(topic_recorded(fx.sink, fault_topic));
        auto fr = api::deserialize<api::FaultReport>(payload_for(fx.sink, fault_topic));
        CHECK(fr.type == api::FaultType::Internal);
        REQUIRE(fr.message.has_value());
        CHECK(value_of(fr.message) == "last_fault unset");
        auto decoded = published_state(payload_for(fx.sink, state_topic));
        CHECK(decoded == StateId::Faulted);
    }

    // m2e/query_state is operator-facing: it backs logging and the current-state
    // display in a UI. A faulted simulator is precisely when that answer
    // matters, so Faulted must answer the query like the other ten states do
    // rather than swallowing it in the inert group.
    SECTION("Faulted: QueryState publishes Faulted, no transition") {
        auto ctx = fx.make_ctx();
        ctx->vars.last_fault = api::FaultReport{api::FaultType::Internal, std::nullopt, std::nullopt};
        Faulted s{*ctx};
        auto result = s.feed(Event{EventKind::QueryState});
        CHECK(result.new_state == nullptr);
        CHECK(result.unhandled == false);
        REQUIRE(topic_recorded(fx.sink, state_topic));
        auto decoded = published_state(payload_for(fx.sink, state_topic));
        CHECK(decoded == StateId::Faulted);
    }

    SECTION("Faulted: QueryState answers again after enter already published") {
        // Clearing the sink after enter() proves the answer is a fresh publish
        // driven by the query, not the one Faulted.enter emitted.
        auto ctx = fx.make_ctx();
        ctx->vars.last_fault = api::FaultReport{api::FaultType::Internal, std::nullopt, std::nullopt};
        Faulted s{*ctx};
        s.enter();
        REQUIRE(topic_recorded(fx.sink, state_topic));
        fx.sink.clear();
        REQUIRE_FALSE(topic_recorded(fx.sink, state_topic));

        auto result = s.feed(Event{EventKind::QueryState});

        CHECK(result.new_state == nullptr);
        REQUIRE(topic_recorded(fx.sink, state_topic));
        auto decoded = published_state(payload_for(fx.sink, state_topic));
        CHECK(decoded == StateId::Faulted);
    }

    SECTION("Faulted: other events are unhandled") {
        auto ctx = fx.make_ctx();
        ctx->vars.last_fault = api::FaultReport{api::FaultType::Internal, std::nullopt, std::nullopt};
        Faulted s{*ctx};
        auto result = s.feed(Event{EventKind::PatchCar});
        CHECK(result.new_state == nullptr);
        CHECK(result.unhandled == true);
    }
}

TEST_CASE("EvController group3 transitions", "[evctl][group3]") {
    TestFixture fx;
    const auto ack_topic = fx.topics.everest_to_extern("command_ack");

    SECTION("Plugged: latched AcIsoD20{three_phases=true} -> SlacMatching") {
        auto ctx = fx.make_ctx();
        auto d20 = car_patch("ISO15118_20", "AC");
        d20.edits["ac"]["max_current_a"] = d20.edits["ac"]["charging_current_a"] = 16.0f;
        d20.edits["ac"]["phases"] = 3;
        ctx->pending_car = merge_patch(ctx->pending_car, d20);
        Plugged s{*ctx};
        auto result = s.feed(Event{BeginSessionEvt{}});
        CHECK_FALSE(result.new_state);
        result = s.feed(Event{BspMeasurementPayload{5.0f, {}, {}}});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::SlacMatching);
        CHECK_FALSE(ctx->vars.session->selected);
        CHECK_FALSE(topic_recorded(fx.sink, ack_topic));
    }

    SECTION("Plugged: latched DcIsoD20 -> SlacMatching") {
        auto ctx = fx.make_ctx();
        ctx->pending_car = merge_patch(ctx->pending_car, car_patch("ISO15118_20", "DC"));
        Plugged s{*ctx};
        auto result = s.feed(Event{BeginSessionEvt{}});
        CHECK_FALSE(result.new_state);
        result = s.feed(Event{BspMeasurementPayload{5.0f, {}, {}}});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::SlacMatching);
        CHECK_FALSE(ctx->vars.session->selected);
        CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "set_ac_max_current"));
        CHECK_FALSE(topic_recorded(fx.sink, ack_topic));
    }

    SECTION("Plugged: latched AC D20 still calls set_desired_ac_params") {
        auto ctx = fx.make_ctx();
        auto d20 = car_patch("ISO15118_20", "AC");
        d20.edits["ac"]["max_current_a"] = d20.edits["ac"]["charging_current_a"] = 20.0f;
        d20.edits["ac"]["max_charge_power_w"] = 13800;
        d20.edits["ac"]["phases"] = 1;
        ctx->pending_car = merge_patch(ctx->pending_car, d20);
        Plugged s{*ctx};
        auto result = s.feed(Event{BeginSessionEvt{}});
        CHECK_FALSE(result.new_state);
        result = s.feed(Event{BspMeasurementPayload{5.0f, {}, {}}});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::SlacMatching);
        CHECK(ctx->vars.charging_current_a == 20);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_three_phases(three_phases=false)"));
    }

    SECTION("Plugged: latched DcIsoD20{mcs=set} -> SlacMatching") {
        auto ctx = fx.make_ctx();
        auto params = car_patch("ISO15118_20", "DC");
        params.edits["services"] = {"MCS"};
        params.edits["inlet"] = "MCS";
        ctx->pending_car = merge_patch(ctx->pending_car, params);
        Plugged s{*ctx};
        auto result = s.feed(Event{BeginSessionEvt{}});
        CHECK_FALSE(result.new_state);
        result = s.feed(Event{BspMeasurementPayload{5.0f, {}, {}}});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::SlacMatching);
        CHECK_FALSE(ctx->vars.session->selected);
        CHECK(ctx->car().inlet == api::CarInlet::MCS);
        CHECK_FALSE(topic_recorded(fx.sink, ack_topic));
    }

    SECTION("Plugged: reconfigure mid-session leaves live session; next plug uses new config") {
        auto ctx = fx.make_ctx();
        ctx->pending_car = merge_patch(
            ctx->pending_car,
            api::CarProfilePatch{{{"protocols", {"IEC61851"}},
                                  {"services", {"AC"}},
                                  {"ac", {{"max_current_a", 20.0}, {"charging_current_a", 20.0}, {"phases", 1}}}}});
        Plugged s{*ctx};
        s.enter();
        s.feed(Event{BeginSessionEvt{ctx->vars.plug_generation}});
        REQUIRE(ctx->vars.session.has_value());
        CHECK_FALSE(ctx->vars.session->selected);

        ctx->patch_car(car_patch("ISO15118_2", "DC"));
        CHECK_FALSE(ctx->vars.session->selected);
        REQUIRE(ctx->active_car);
        CHECK(ctx->pending_car.services.front() == api::CarService::DC);

        s.feed(pilot_input(::types::board_support_common::Event::Disconnected));
        Unplugged u{*ctx};
        u.enter();
        CHECK_FALSE(ctx->vars.session.has_value());
        Plugged s2{*ctx};
        s2.enter();
        auto result = s2.feed(Event{BeginSessionEvt{ctx->vars.plug_generation}});
        CHECK_FALSE(result.new_state);
        result = s2.feed(Event{BspMeasurementPayload{5.0f, {}, {}}});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::SlacMatching);
        CHECK_FALSE(ctx->vars.session->selected);
    }

    SECTION("Plugged: latched ChargingCurve stashes pending_curve, does not append") {
        auto ctx = fx.make_ctx();
        Plugged s{*ctx};
        auto params = car_patch("IEC61851", "AC");
        params.edits["ac"]["max_current_a"] = params.edits["ac"]["charging_current_a"] = 16.0f;
        params.edits["ac"]["phases"] = 3;
        api::ChargingCurve curve;
        curve.loop = false;
        api::CurvePoint p0;
        p0.t_offset_ms = 2000;
        p0.current_a = 12.0f;
        p0.three_phases = true;
        curve.points.push_back(p0);
        api::CurvePoint p1;
        p1.t_offset_ms = 5000;
        p1.current_a = 8.0f;
        p1.three_phases = false;
        curve.points.push_back(p1);
        params.edits["session"]["curve"] = nlohmann::json::parse(api::serialize(curve));
        ctx->pending_car = merge_patch(ctx->pending_car, params);
        auto result = s.feed(Event{BeginSessionEvt{}});
        CHECK(result.new_state == nullptr);
        CHECK_FALSE(ctx->vars.session->selected);
        REQUIRE(ctx->vars.pending_curve().has_value());
        CHECK(value_of(ctx->vars.pending_curve()).points.size() == 2);
        CHECK_FALSE(ctx->curve.active());
        CHECK_FALSE(topic_recorded(fx.sink, ack_topic));
    }

    SECTION("Plugged: latched DcIso2 offset-0 curve does not append or enqueue") {
        // Offset-0 curve point would land in the runtime queue while still in
        // SlacMatching/V2GNegotiating/BcbToggling, all of which reject
        // SetChargingCurrent. Stashing on ctx.vars defers the append to
        // Charging::enter where the FSM can consume it.
        auto ctx = fx.make_ctx();
        Plugged s{*ctx};
        auto params = car_patch("ISO15118_2", "DC");
        api::ChargingCurve curve;
        curve.loop = false;
        api::CurvePoint p0;
        p0.t_offset_ms = 0;
        p0.current_a = 10.0f;
        p0.three_phases = false;
        curve.points.push_back(p0);
        api::CurvePoint p1;
        p1.t_offset_ms = 1000;
        p1.current_a = 20.0f;
        p1.three_phases = false;
        curve.points.push_back(p1);
        params.edits["session"]["curve"] = nlohmann::json::parse(api::serialize(curve));
        ctx->pending_car = merge_patch(ctx->pending_car, params);
        auto result = s.feed(Event{BeginSessionEvt{}});
        CHECK_FALSE(result.new_state);
        result = s.feed(Event{BspMeasurementPayload{5.0f, {}, {}}});
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::SlacMatching);
        CHECK(fx.timer.enqueued_events.empty());
        CHECK_FALSE(topic_recorded(fx.sink, ack_topic));
        REQUIRE(ctx->vars.pending_curve().has_value());
        CHECK_FALSE(ctx->curve.active());
    }

    SECTION("Charging::enter appends pending_curve and fires offset-0 inline") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        api::ChargingCurve curve;
        curve.loop = false;
        api::CurvePoint p0;
        p0.t_offset_ms = 0;
        p0.current_a = 10.0f;
        p0.three_phases = false;
        curve.points.push_back(p0);
        api::CurvePoint p1;
        p1.t_offset_ms = 1000;
        p1.current_a = 20.0f;
        p1.three_phases = false;
        curve.points.push_back(p1);
        ensure_session(*ctx).pending_curve = curve;

        Charging s{*ctx};
        s.enter();

        CHECK_FALSE(ctx->vars.pending_curve().has_value());
        CHECK(ctx->curve.active());
        CHECK(ctx->curve.step_count() == 2);
        REQUIRE(fx.timer.enqueued_events.size() == 1);
        CHECK(kind_of(fx.timer.enqueued_events[0]) == EventKind::SetChargingCurrent);
        const auto& sc = std::get<api::SetChargingCurrentParams>(fx.timer.enqueued_events[0].payload);
        CHECK(sc.current_a == 10.0f);
        CHECK_FALSE(sc.three_phases);
    }

    SECTION("Charging::enter appends pending_curve with loop=true") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        api::ChargingCurve curve;
        curve.loop = true;
        api::CurvePoint p0;
        p0.t_offset_ms = 1000;
        p0.current_a = 12.0f;
        p0.three_phases = true;
        curve.points.push_back(p0);
        api::CurvePoint p1;
        p1.t_offset_ms = 3000;
        p1.current_a = 8.0f;
        p1.three_phases = true;
        curve.points.push_back(p1);
        ensure_session(*ctx).pending_curve = curve;

        Charging s{*ctx};
        s.enter();

        CHECK_FALSE(ctx->vars.pending_curve().has_value());
        REQUIRE(ctx->curve.active());
        CHECK(ctx->curve.step_count() == 2);
        CHECK(fx.timer.enqueued_events.empty());

        ctx->curve.on_timer_fire(*ctx);
        REQUIRE(fx.timer.enqueued_events.size() == 1);
        CHECK(std::get<api::SetChargingCurrentParams>(fx.timer.enqueued_events[0].payload).current_a == 12.0f);

        ctx->curve.on_timer_fire(*ctx);
        REQUIRE(fx.timer.enqueued_events.size() == 3);
        CHECK(std::get<api::SetChargingCurrentParams>(fx.timer.enqueued_events[1].payload).current_a == 8.0f);
        CHECK(std::get<api::SetChargingCurrentParams>(fx.timer.enqueued_events[2].payload).current_a == 12.0f);
        CHECK(kind_of(fx.timer.enqueued_events[0]) == EventKind::SetChargingCurrent);
        CHECK(kind_of(fx.timer.enqueued_events[1]) == EventKind::SetChargingCurrent);
        CHECK(kind_of(fx.timer.enqueued_events[2]) == EventKind::SetChargingCurrent);

        // Dispatcher remains active and re-armed with a strictly positive
        // delay (a zero arm would disarm the underlying timerfd).
        CHECK(ctx->curve.active());
        REQUIRE_FALSE(fx.timer.curve_timer_arms.empty());
        CHECK(fx.timer.curve_timer_arms.back() > std::chrono::milliseconds(0));
    }

    SECTION("Charging::enter without pending_curve is a no-op for the dispatcher") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        Charging s{*ctx};
        s.enter();
        CHECK_FALSE(ctx->vars.pending_curve().has_value());
        CHECK_FALSE(ctx->curve.active());
        CHECK(fx.timer.enqueued_events.empty());
    }

    SECTION("Unplugged::enter clears pending_curve so it does not leak across sessions") {
        auto ctx = fx.make_ctx();
        api::ChargingCurve curve;
        curve.loop = false;
        api::CurvePoint p0;
        p0.t_offset_ms = 0;
        p0.current_a = 10.0f;
        curve.points.push_back(p0);
        ensure_session(*ctx).pending_curve = curve;

        Unplugged s{*ctx};
        s.enter();
        CHECK_FALSE(ctx->vars.pending_curve().has_value());
        CHECK_FALSE(ctx->vars.session.has_value());
    }

    SECTION("Faulted::enter clears pending_curve") {
        auto ctx = fx.make_ctx();
        api::ChargingCurve curve;
        api::CurvePoint p0;
        p0.t_offset_ms = 0;
        p0.current_a = 10.0f;
        curve.points.push_back(p0);
        ensure_session(*ctx).pending_curve = curve;
        ctx->vars.last_fault = api::FaultReport{api::FaultType::Internal, std::string{"x"}, std::nullopt};

        Faulted s{*ctx};
        s.enter();
        CHECK_FALSE(ctx->vars.pending_curve().has_value());
        CHECK_FALSE(ctx->vars.session.has_value());
    }

    SECTION("transition_to_disabled clears pending_curve") {
        auto ctx = fx.make_ctx();
        api::ChargingCurve curve;
        api::CurvePoint p0;
        p0.t_offset_ms = 0;
        p0.current_a = 10.0f;
        curve.points.push_back(p0);
        ensure_session(*ctx).pending_curve = curve;

        auto result = transition_to_disabled(*ctx);
        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Disabled);
        CHECK_FALSE(ctx->vars.pending_curve().has_value());
        CHECK_FALSE(ctx->vars.session.has_value());
    }

    SECTION("session teardown drops all session state in one shot") {
        // Populate every session-scoped field, then exercise each of the
        // three end paths. After any of them ctx.vars.session is nullopt and
        // every former field reads as "no session"; no field can be
        // forgotten because there is only one thing to reset.
        auto populate = [](FsmContext& c) {
            api::ChargingCurve curve;
            api::CurvePoint p0;
            p0.t_offset_ms = 0;
            p0.current_a = 10.0f;
            curve.points.push_back(p0);
            auto& sess = ensure_session(c);
            sess.selected =
                api::Selected{api::CarProtocol::ISO15118_20, api::CarService::MCS_BPT, api::CarPayment::EIM};
            sess.pending_curve = curve;
        };
        auto assert_gone = [](FsmContext& c) {
            CHECK_FALSE(c.vars.session.has_value());
            CHECK_FALSE(c.vars.selected());
            CHECK_FALSE(c.vars.mcs_transfer());
            CHECK_FALSE(c.vars.pending_curve().has_value());
        };

        SECTION("Unplugged::enter") {
            auto ctx = fx.make_ctx();
            populate(*ctx);
            Unplugged s{*ctx};
            s.enter();
            assert_gone(*ctx);
        }
        SECTION("Faulted::enter") {
            auto ctx = fx.make_ctx();
            populate(*ctx);
            ctx->vars.last_fault = api::FaultReport{api::FaultType::Internal, std::string{"x"}, std::nullopt};
            Faulted s{*ctx};
            s.enter();
            assert_gone(*ctx);
        }
        SECTION("transition_to_disabled") {
            auto ctx = fx.make_ctx();
            populate(*ctx);
            auto result = transition_to_disabled(*ctx);
            REQUIRE(result.new_state);
            assert_gone(*ctx);
        }
    }

    SECTION("full session lifecycle per mode populates then clears session") {
        struct Case {
            api::CarProfilePatch params;
            api::ChargeMode mode;
        };
        std::vector<Case> cases{
            {api::CarProfilePatch{{{"protocols", {"IEC61851"}},
                                   {"services", {"AC"}},
                                   {"ac", {{"max_current_a", 20.0}, {"charging_current_a", 20.0}, {"phases", 1}}}}},
             api::ChargeMode::AcIec},
            {car_patch("ISO15118_2", "AC"), api::ChargeMode::AcIso2},
            {car_patch("ISO15118_20", "AC"), api::ChargeMode::AcIsoD20},
            {car_patch("ISO15118_2", "DC"), api::ChargeMode::DcIso2},
            {car_patch("ISO15118_20", "DC"), api::ChargeMode::DcIsoD20},
        };
        for (const auto& tc : cases) {
            auto ctx = fx.make_ctx();
            ctx->pending_car = merge_patch(ctx->pending_car, tc.params);
            Plugged s{*ctx};
            s.feed(Event{BeginSessionEvt{}});
            REQUIRE(ctx->vars.session.has_value());
            CHECK_FALSE(ctx->vars.session->selected);

            Unplugged u{*ctx};
            u.enter();
            CHECK_FALSE(ctx->vars.session.has_value());
            CHECK_FALSE(ctx->vars.selected());
        }
    }

    SECTION("Unplugged::enter clears target_stop_queued so on_battery_full re-arms next session") {
        auto ctx = fx.make_ctx();
        ctx->vars.target_stop_queued = true;
        Unplugged s{*ctx};
        s.enter();
        CHECK_FALSE(ctx->vars.target_stop_queued);
    }

    SECTION("Faulted::enter clears target_stop_queued") {
        auto ctx = fx.make_ctx();
        ctx->vars.target_stop_queued = true;
        ctx->vars.last_fault = api::FaultReport{api::FaultType::Internal, std::string{"x"}, std::nullopt};
        Faulted s{*ctx};
        s.enter();
        CHECK_FALSE(ctx->vars.target_stop_queued);
    }

    SECTION("Faulted::enter without last_fault still clears target_stop_queued") {
        auto ctx = fx.make_ctx();
        ctx->vars.target_stop_queued = true;
        ctx->vars.last_fault.reset();
        Faulted s{*ctx};
        s.enter();
        CHECK_FALSE(ctx->vars.target_stop_queued);
    }

    SECTION("transition_to_disabled clears target_stop_queued") {
        auto ctx = fx.make_ctx();
        ctx->vars.target_stop_queued = true;
        auto result = transition_to_disabled(*ctx);
        REQUIRE(result.new_state);
        CHECK_FALSE(ctx->vars.target_stop_queued);
    }

    SECTION("AcIec end-to-end: Plugged -> Charging via PWM fires offset-0 step inline") {
        // Drives the full handoff: BeginSession (post-plug self-advance)
        // resolves the latched config and stashes the curve while Plugged
        // stays put; the subsequent BspMeasurement (PWM in the (7, 97)
        // window) transitions to Charging, whose enter() appends and fires
        // the offset-0 step. No SetChargingCurrent ack is rejected anywhere
        // along the path.
        auto ctx = fx.make_ctx();
        Plugged plugged{*ctx};

        auto params = car_patch("IEC61851", "AC");
        api::ChargingCurve curve;
        curve.loop = false;
        api::CurvePoint p0;
        p0.t_offset_ms = 0;
        p0.current_a = 14.0f;
        p0.three_phases = true;
        curve.points.push_back(p0);
        api::CurvePoint p1;
        p1.t_offset_ms = 2000;
        p1.current_a = 10.0f;
        p1.three_phases = true;
        curve.points.push_back(p1);
        params.edits["session"]["curve"] = nlohmann::json::parse(api::serialize(curve));
        ctx->pending_car = merge_patch(ctx->pending_car, params);

        auto start_result = plugged.feed(Event{BeginSessionEvt{}});
        CHECK(start_result.new_state == nullptr);
        REQUIRE(ctx->vars.pending_curve().has_value());
        CHECK_FALSE(ctx->curve.active());
        CHECK(fx.timer.enqueued_events.empty());
        CHECK_FALSE(topic_recorded(fx.sink, ack_topic));

        Event bsp_ev{EventKind::BspMeasurement};
        BspMeasurementPayload m{};
        m.cp_pwm_duty_cycle = 50;
        bsp_ev.payload = m;
        auto bsp_result = plugged.feed(bsp_ev);
        REQUIRE(bsp_result.new_state);
        REQUIRE(bsp_result.new_state->get_id() == StateId::AcBasic);
        bsp_result.new_state->enter();
        auto basic = std::move(bsp_result.new_state);
        bsp_result = basic->feed(bsp_ev);
        REQUIRE(bsp_result.new_state);
        REQUIRE(bsp_result.new_state->get_id() == StateId::Charging);

        bsp_result.new_state->enter();
        CHECK_FALSE(ctx->vars.pending_curve().has_value());
        REQUIRE(ctx->curve.active());
        REQUIRE(fx.timer.enqueued_events.size() == 1);
        CHECK(kind_of(fx.timer.enqueued_events[0]) == EventKind::SetChargingCurrent);
        const auto& sc = std::get<api::SetChargingCurrentParams>(fx.timer.enqueued_events[0].payload);
        CHECK(sc.current_a == 14.0f);
        CHECK_FALSE(topic_recorded(fx.sink, ack_topic));
    }

    SECTION("DcIso2 end-to-end: Plugged -> SlacMatching -> V2GNegotiating -> Charging") {
        // Drives Plugged -> SlacMatching -> V2GNegotiating -> Charging via
        // the canonical DC ISO 2 event sequence. The offset-0 curve point
        // must reach the runtime queue exactly once, via Charging::enter, and
        // none of the intermediate states must publish a Rejected
        // set_charging_current ack.
        auto ctx = fx.make_ctx();
        Plugged plugged{*ctx};

        auto params = car_patch("ISO15118_2", "DC");
        api::ChargingCurve curve;
        curve.loop = false;
        api::CurvePoint p0;
        p0.t_offset_ms = 0;
        p0.current_a = 32.0f;
        p0.three_phases = false;
        curve.points.push_back(p0);
        api::CurvePoint p1;
        p1.t_offset_ms = 5000;
        p1.current_a = 16.0f;
        p1.three_phases = false;
        curve.points.push_back(p1);
        params.edits["session"]["curve"] = nlohmann::json::parse(api::serialize(curve));
        ctx->pending_car = merge_patch(ctx->pending_car, params);

        auto start_result = plugged.feed(Event{BeginSessionEvt{}});
        CHECK_FALSE(start_result.new_state);
        start_result = plugged.feed(Event{BspMeasurementPayload{5.0f, {}, {}}});
        REQUIRE(start_result.new_state);
        CHECK(start_result.new_state->get_id() == StateId::SlacMatching);
        REQUIRE(ctx->vars.pending_curve().has_value());
        CHECK_FALSE(ctx->curve.active());
        CHECK(fx.timer.enqueued_events.empty());

        start_result.new_state->enter();
        SlacMatching& slac = static_cast<SlacMatching&>(*start_result.new_state);
        Event slac_ev{EventKind::SlacState};
        slac_ev.payload = SlacStatePayload{"MATCHED"};
        auto slac_result = slac.feed(slac_ev);
        REQUIRE(slac_result.new_state);
        CHECK(slac_result.new_state->get_id() == StateId::V2GNegotiating);
        CHECK(fx.timer.enqueued_events.empty());

        slac_result.new_state->enter();
        V2GNegotiating& v2g = static_cast<V2GNegotiating&>(*slac_result.new_state);
        // DC ISO: ev_power_ready (CableCheck/PreCharge gate) asserts CP=C and
        // holds; it does NOT enter Charging. dc_power_on (PreCharge complete)
        // is the charge-loop entry milestone.
        v2g.feed(Event{
            IsoNegotiationEvt{api::Selected{api::CarProtocol::ISO15118_2, api::CarService::DC, api::CarPayment::EIM}}});
        auto pr_result = v2g.feed(Event{EventKind::IsoNegotiation});
        CHECK(pr_result.new_state == nullptr);
        auto v2g_result = v2g.feed(Event{EventKind::IsoDcPowerOn});
        REQUIRE(v2g_result.new_state);
        CHECK(v2g_result.new_state->get_id() == StateId::Charging);
        CHECK(fx.timer.enqueued_events.empty());

        v2g_result.new_state->enter();
        CHECK_FALSE(ctx->vars.pending_curve().has_value());
        REQUIRE(ctx->curve.active());
        REQUIRE(fx.timer.enqueued_events.size() == 1);
        CHECK(kind_of(fx.timer.enqueued_events[0]) == EventKind::SetChargingCurrent);
        const auto& sc = std::get<api::SetChargingCurrentParams>(fx.timer.enqueued_events[0].payload);
        CHECK(sc.current_a == 32.0f);
        CHECK_FALSE(topic_recorded(fx.sink, ack_topic));
    }
}

// ---- exception isolation in event dispatch -------------------------------
//
// The event variant is the single source of truth: an event's discriminant
// is its active alternative, so a producer cannot construct a tag/payload
// mismatch and `std::get<T>(ev.payload)` in a state handler can no longer
// throw `std::bad_variant_access`. `feed_with_fault_isolation` still guards
// the loop thread against any exception escaping `feed` (e.g. a throwing
// peer action callback): it logs the failure and forces the FSM into
// Faulted(Internal).

namespace {

// Builds an FsmContext whose bsp.set_cp peer action throws the first time it
// is driven to Cp state B, so Faulted::enter can still set B.
// Unplugged::enter() drives state A (so initial seeding is fine);
// Plugged::enter() drives state B, so a Unplugged -> Plugged transition
// surfaces the exception out of fsm->feed without any contrived variant state.
// set_cp(B) throws the first `b_throws` times, every time when negative.
std::unique_ptr<FsmContext> make_ctx_with_throwing_set_cp(TestFixture& fx, int b_throws = -1,
                                                          bool iso_stop_throws = false,
                                                          bool fault_publish_throws = false) {
    PeerActions actions = make_peer_actions(fx.mocks);
    actions.bsp.set_cp = [&fx, b_throws](::types::ev_board_support::EvCpState s) mutable {
        if (s == ::types::ev_board_support::EvCpState::B && b_throws != 0) {
            if (b_throws > 0) {
                --b_throws;
            }
            throw std::runtime_error("simulated peer action failure");
        }
        fx.mocks.bsp.call_set_cp_state(s);
    };
    if (iso_stop_throws) {
        actions.iso.stop_charging = [] { throw std::runtime_error("simulated iso stop failure"); };
    }
    return std::make_unique<FsmContext>(
        std::move(actions),
        [&fx, fault_publish_throws](const std::string& topic, const std::string& payload) {
            if (fault_publish_throws && topic == fx.topics.everest_to_extern("fault")) {
                throw std::runtime_error("simulated publish failure");
            }
            fx.sink(topic, payload);
        },
        [&fx](std::chrono::milliseconds ms) { fx.timer.arm(ms); }, [&fx]() { fx.timer.cancel(); },
        [&fx](int ms) { fx.timer.arm_tick(ms); }, [&fx]() { fx.timer.disarm_tick(); },
        [&fx](Event ev) { fx.timer.record_enqueue(std::move(ev)); },
        [&fx](std::chrono::milliseconds ms) { fx.timer.arm_curve(ms); }, fx.cfg, fx.topics);
}

} // namespace

TEST_CASE("EvCtlRuntime feed_with_fault_isolation", "[evctl][fault_isolation]") {
    TestFixture fx;

    SECTION("raw fsm->feed propagates an exception from a peer action") {
        auto ctx = make_ctx_with_throwing_set_cp(fx);
        auto fsm = std::make_unique<fsm::v2::FSM<StateBase>>(std::make_unique<Unplugged>(*ctx));

        CHECK_THROWS_AS(fsm->feed(pilot_input(::types::board_support_common::Event::A)), std::runtime_error);
    }

    SECTION("feed_with_fault_isolation catches the exception and reseeds to Faulted(Internal)") {
        auto ctx = make_ctx_with_throwing_set_cp(fx);
        auto fsm = std::make_unique<fsm::v2::FSM<StateBase>>(std::make_unique<Unplugged>(*ctx));
        CHECK(fsm->get_current_state_id() == StateId::Unplugged);

        CHECK_NOTHROW(feed_with_fault_isolation(fsm, *ctx, pilot_input(::types::board_support_common::Event::A)));

        REQUIRE(fsm);
        CHECK(fsm->get_current_state_id() == StateId::Faulted);

        REQUIRE(ctx->vars.last_fault.has_value());
        CHECK(value_of(ctx->vars.last_fault).type == api::FaultType::Internal);
        REQUIRE(value_of(ctx->vars.last_fault).message.has_value());
        CHECK_FALSE(value_of(value_of(ctx->vars.last_fault).message).empty());

        // Faulted::enter has published the fault + state externally. The
        // Unplugged ctor also published once on the state topic, so take the
        // most recent state record.
        auto state_topic = fx.topics.everest_to_extern("state");
        auto last_state_it = std::find_if(fx.sink.records.rbegin(), fx.sink.records.rend(),
                                          [&](const auto& kv) { return kv.first == state_topic; });
        REQUIRE(last_state_it != fx.sink.records.rend());
        auto decoded_state = published_state(last_state_it->second);
        CHECK(decoded_state == StateId::Faulted);
        auto fault_topic = fx.topics.everest_to_extern("fault");
        REQUIRE(topic_recorded(fx.sink, fault_topic));
        auto decoded_fault = api::deserialize<api::FaultReport>(payload_for(fx.sink, fault_topic));
        CHECK(decoded_fault.type == api::FaultType::Internal);
    }

    SECTION("Faulted retries the release of a held C that threw") {
        auto ctx = make_ctx_with_throwing_set_cp(fx, 1);
        auto fsm = std::make_unique<fsm::v2::FSM<StateBase>>(std::make_unique<Unplugged>(*ctx));
        ctx->set_cp(::types::ev_board_support::EvCpState::C);
        fx.mocks.bsp.clear();

        feed_with_fault_isolation(fsm, *ctx, pilot_input(::types::board_support_common::Event::A));

        REQUIRE(fsm);
        CHECK(fsm->get_current_state_id() == StateId::Faulted);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=B)"));
    }

    SECTION("Faulted roots the FSM even when its own peer calls throw") {
        const bool iso_stop_throws = GENERATE(false, true);
        auto ctx = make_ctx_with_throwing_set_cp(fx, -1, iso_stop_throws);
        auto fsm = std::make_unique<fsm::v2::FSM<StateBase>>(std::make_unique<Unplugged>(*ctx));
        ctx->set_cp(::types::ev_board_support::EvCpState::C);

        CHECK_NOTHROW(feed_with_fault_isolation(fsm, *ctx, pilot_input(::types::board_support_common::Event::A)));

        REQUIRE(fsm);
        CHECK(fsm->get_current_state_id() == StateId::Faulted);
        const auto fault_topic = fx.topics.everest_to_extern("fault");
        REQUIRE(topic_recorded(fx.sink, fault_topic));
        const auto fault = api::deserialize<api::FaultReport>(payload_for(fx.sink, fault_topic));
        REQUIRE(fault.message.has_value());
        CHECK(value_of(fault.message).find("could not release CP to B") != std::string::npos);
        if (iso_stop_throws) {
            CHECK(value_of(fault.message).find("could not stop the V2G session") != std::string::npos);
        }
        REQUIRE(ctx->vars.last_fault.has_value());
        CHECK(value_of(ctx->vars.last_fault).message == fault.message);
        const auto state_topic = fx.topics.everest_to_extern("state");
        const auto last_state = std::find_if(fx.sink.records.rbegin(), fx.sink.records.rend(),
                                             [&](const auto& kv) { return kv.first == state_topic; });
        REQUIRE(last_state != fx.sink.records.rend());
        CHECK(published_state(last_state->second) == StateId::Faulted);
    }

    SECTION("Faulted publishes its state when the fault publish throws") {
        auto ctx = make_ctx_with_throwing_set_cp(fx, 1, false, true);
        auto fsm = std::make_unique<fsm::v2::FSM<StateBase>>(std::make_unique<Unplugged>(*ctx));

        CHECK_NOTHROW(feed_with_fault_isolation(fsm, *ctx, pilot_input(::types::board_support_common::Event::A)));

        REQUIRE(fsm);
        REQUIRE(ctx->vars.last_fault.has_value());
        REQUIRE(value_of(ctx->vars.last_fault).message.has_value());
        CHECK(value_of(value_of(ctx->vars.last_fault).message).find("could not publish the fault") !=
              std::string::npos);
        const auto state_topic = fx.topics.everest_to_extern("state");
        const auto last_state = std::find_if(fx.sink.records.rbegin(), fx.sink.records.rend(),
                                             [&](const auto& kv) { return kv.first == state_topic; });
        REQUIRE(last_state != fx.sink.records.rend());
        CHECK(published_state(last_state->second) == StateId::Faulted);
    }

    SECTION("feed_with_fault_isolation is a pass-through for well-formed events") {
        auto ctx = fx.make_ctx();
        auto fsm = std::make_unique<fsm::v2::FSM<StateBase>>(std::make_unique<Unplugged>(*ctx));

        CHECK_NOTHROW(feed_with_fault_isolation(fsm, *ctx, pilot_input(::types::board_support_common::Event::A)));
        CHECK(fsm->get_current_state_id() == StateId::Plugged);
        CHECK_FALSE(ctx->vars.last_fault.has_value());
    }
}

// m2e/query_state is the pull-model state feed an operator log or a UI reads.
// Its value depends on every state answering: one silent state shows a stale
// value with no error, which is how Faulted's inert arm went unnoticed for as
// long as it did. The per-state sections above cover eight of twelve states and
// are easy to forget; this case states the property once over all twelve, so
// the gap is visible as a missing SECTION rather than as absent coverage.
TEST_CASE("Every FSM state answers QueryState with its own id", "[evctl][query_state]") {
    TestFixture fx;
    const auto state_topic = fx.topics.everest_to_extern("state");

    auto answers_with_own_id = [&](auto make_state) {
        auto ctx = fx.make_ctx();
        // enter() is deliberately not run: the query must be answered by feed()
        // alone, which is what a late subscriber actually reaches. last_fault is
        // seeded only to keep the setup uniform; no QueryState arm reads it.
        ctx->vars.last_fault = api::FaultReport{api::FaultType::Internal, std::nullopt, std::nullopt};
        auto state = make_state(*ctx);
        const auto expected = state->get_id();
        fx.sink.clear();

        auto result = state->feed(Event{EventKind::QueryState});

        CHECK(result.unhandled == false);
        CHECK(result.new_state == nullptr);
        REQUIRE(topic_recorded(fx.sink, state_topic));
        CHECK(published_state(payload_for(fx.sink, state_topic)) == expected);
    };

    SECTION("Disabled") {
        answers_with_own_id([](FsmContext& c) { return std::make_unique<Disabled>(c); });
    }
    SECTION("Unplugged") {
        answers_with_own_id([](FsmContext& c) { return std::make_unique<Unplugged>(c); });
    }
    SECTION("Plugged") {
        answers_with_own_id([](FsmContext& c) { return std::make_unique<Plugged>(c); });
    }
    SECTION("SlacMatching") {
        answers_with_own_id([](FsmContext& c) { return std::make_unique<SlacMatching>(c); });
    }
    SECTION("V2GNegotiating") {
        answers_with_own_id([](FsmContext& c) { return std::make_unique<V2GNegotiating>(c); });
    }
    SECTION("BcbToggling") {
        answers_with_own_id([](FsmContext& c) { return std::make_unique<BcbToggling>(c); });
    }
    SECTION("Charging") {
        answers_with_own_id([](FsmContext& c) { return std::make_unique<Charging>(c); });
    }
    SECTION("ChargingPwmPaused") {
        answers_with_own_id([](FsmContext& c) { return std::make_unique<ChargingPwmPaused>(c); });
    }
    SECTION("Paused") {
        answers_with_own_id([](FsmContext& c) { return std::make_unique<Paused>(c); });
    }
    SECTION("Stopping") {
        answers_with_own_id([](FsmContext& c) { return std::make_unique<Stopping>(c); });
    }
    SECTION("Faulted") {
        answers_with_own_id([](FsmContext& c) { return std::make_unique<Faulted>(c); });
    }
    SECTION("ChargerFault") {
        answers_with_own_id([](FsmContext& c) { return std::make_unique<ChargerFault>(c); });
    }
}

TEST_CASE("Disable resets SLAC", "[evctl][transitions][disable]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::DcIso2);
    StateBase::ContainerType state;
    SECTION("from SlacMatching") {
        state = std::make_unique<SlacMatching>(*ctx);
    }
    SECTION("from Charging") {
        state = std::make_unique<Charging>(*ctx);
    }
    fx.mocks.slac.clear();
    auto result = state->feed(Event{EventKind::Disable});
    REQUIRE(result.new_state);
    CHECK(result.new_state->get_id() == StateId::Disabled);
    CHECK(fx.mocks.slac.records == std::vector<std::string>{"reset()"});
}

TEST_CASE("ISO AC PWM loss samples the car hook and resumes on running PWM", "[evctl][transfer]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->activate_car();
    ensure_session(*ctx).selected =
        api::Selected{api::CarProtocol::ISO15118_2, api::CarService::AC, api::CarPayment::EIM};
    ctx->vars.iso_session_active = true;
    Charging transfer{*ctx};
    transfer.enter();
    const Event running{BspMeasurementPayload{5, {}, {}}};
    const Event off{BspMeasurementPayload{100, {}, {}}};
    const auto sample = [&](const Event& event) {
        EvCtlRuntime::apply_passthrough_vars(*ctx, event);
        return transfer.feed(event);
    };
    CHECK_FALSE(sample(running).new_state);
    CHECK_FALSE(sample(off).new_state);
    CHECK(ctx->vars.commanded_cp == ::types::ev_board_support::EvCpState::C);
    ctx->set_behaviors({{{"on_pwm_off_during_iso", "drop_to_b"}}});
    CHECK_FALSE(sample(off).new_state);
    CHECK_FALSE(sample(running).new_state);
    auto pause = sample(off).new_state;
    REQUIRE(pause);
    pause->enter();
    CHECK(ctx->vars.commanded_cp == ::types::ev_board_support::EvCpState::B);
    CHECK(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=false)"));
    auto resumed = pause->feed(Event{BspMeasurementPayload{5, {}, {}}}).new_state;
    REQUIRE(resumed);
    CHECK(resumed->get_id() == StateId::Charging);
}

// IEC 61851-23 Table CC.14 t502-t504: the EV changes C/D to B within 50 ms of the oscillator turning off.
TEST_CASE("A DC car stops when the charger turns its oscillator off", "[evctl][transfer]") {
    const auto mode = GENERATE(api::ChargeMode::DcIso2, api::ChargeMode::DcIsoD20);
    const auto on_pwm_off = GENERATE("hold_c", "drop_to_b");
    CAPTURE(on_pwm_off);
    TestFixture fx;
    fx.profile["behaviors"]["on_pwm_off_during_iso"] = on_pwm_off;
    auto ctx = fx.make_ctx();
    ctx->activate_car();
    ctx->pilot_present = true;
    set_mode(*ctx, mode);
    ctx->vars.iso_session_active = true;
    ctx->vars.pwm_duty_cycle = 5;
    fsm::v2::FSM<StateBase> machine{std::make_unique<V2GNegotiating>(*ctx)};
    machine.feed(Event{IsoNegotiationEvt{IsoMilestone::PowerReady}});
    SECTION("in CableCheck and PreCharge") {
        REQUIRE(machine.get_current_state_id() == StateId::V2GNegotiating);
    }
    SECTION("in transfer") {
        machine.feed(Event{IsoDcPowerOnEvt{}});
        REQUIRE(machine.get_current_state_id() == StateId::Charging);
    }
    SECTION("while pausing") {
        machine.feed(Event{IsoDcPowerOnEvt{}});
        machine.feed(Event{EventKind::PauseSession});
        REQUIRE(machine.get_current_state_id() == StateId::Paused);
    }
    SECTION("while stopping") {
        machine.feed(Event{IsoDcPowerOnEvt{}});
        machine.feed(Event{EventKind::StopSession});
        REQUIRE(machine.get_current_state_id() == StateId::Stopping);
    }
    REQUIRE(ctx->vars.commanded_cp == ::types::ev_board_support::EvCpState::C);
    fx.mocks.bsp.clear();
    fx.mocks.iso.clear();
    machine.feed(Event{BspMeasurementPayload{100, {}, {}}});
    CHECK(fx.mocks.bsp.records == std::vector<std::string>{"set_cp_state(cp_state=B)", "allow_power_on(value=false)"});
    CHECK(contains_substr(fx.mocks.iso.records, "emergency_shutdown()"));
    CHECK(machine.get_current_state_id() == StateId::Stopping);
}

TEST_CASE("A DC car treats a 3 % to 97 % duty cycle as a running oscillator", "[evctl][transfer]") {
    const auto duty = GENERATE(3.0f, 97.0f);
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->activate_car();
    ctx->pilot_present = true;
    set_mode(*ctx, api::ChargeMode::DcIso2);
    ctx->vars.iso_session_active = true;
    ctx->vars.pwm_duty_cycle = 5;
    fsm::v2::FSM<StateBase> machine{std::make_unique<V2GNegotiating>(*ctx)};
    machine.feed(Event{IsoNegotiationEvt{IsoMilestone::PowerReady}});
    machine.feed(Event{IsoDcPowerOnEvt{}});
    REQUIRE(machine.get_current_state_id() == StateId::Charging);
    machine.feed(Event{BspMeasurementPayload{duty, {}, {}}});
    CHECK(machine.get_current_state_id() == StateId::Charging);
    CHECK(ctx->vars.commanded_cp == ::types::ev_board_support::EvCpState::C);
}

// IEC 61851-23-3 CC.5.2.4: the MCS wake pulse holds C with no oscillator.
TEST_CASE("The MCS wake pulse holds C without an oscillator", "[evctl][transfer][mcs]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::DcIsoD20);
    ctx->pending_car.inlet = api::CarInlet::MCS;
    ctx->pending_car.services = {api::CarService::MCS};
    ensure_session(*ctx).selected =
        api::Selected{api::CarProtocol::ISO15118_20, api::CarService::MCS, api::CarPayment::EIM};
    fsm::v2::FSM<StateBase> machine{std::make_unique<SlacMatching>(*ctx)};
    REQUIRE(ctx->vars.commanded_cp == ::types::ev_board_support::EvCpState::C);
    machine.feed(Event{BspMeasurementPayload{100, {}, {}}});
    CHECK(machine.get_current_state_id() == StateId::SlacMatching);
    CHECK(ctx->vars.commanded_cp == ::types::ev_board_support::EvCpState::C);
}

TEST_CASE("A DC car stops at once when its locked inlet reports Unlocked", "[evctl][transfer][inlet]") {
    const auto mode = GENERATE(api::ChargeMode::DcIso2, api::ChargeMode::DcIsoD20);
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->activate_car();
    ctx->pilot_present = true;
    set_mode(*ctx, mode);
    ctx->vars.iso_session_active = true;
    ctx->inlet_lock = InletLock(std::chrono::seconds(10), [](auto) {});
    ctx->inlet_lock.decide(InletLock::Hook::Plug, InletLock::Policy::LockOnPlug);
    ctx->update_inlet_lock(InletLockUpdate{InletLock::Raw::Locked});
    std::string wire_code;
    ctx->peer_actions.iso.set_connector_lock_fault = [&](auto code, auto) {
        wire_code = code;
        fx.mocks.iso.records.push_back("set_connector_lock_fault()");
    };
    fsm::v2::FSM<StateBase> machine{std::make_unique<V2GNegotiating>(*ctx)};
    machine.feed(Event{IsoNegotiationEvt{IsoMilestone::PowerReady}});
    SECTION("in CableCheck and PreCharge") {
        REQUIRE(machine.get_current_state_id() == StateId::V2GNegotiating);
    }
    SECTION("in transfer") {
        machine.feed(Event{IsoDcPowerOnEvt{}});
        REQUIRE(machine.get_current_state_id() == StateId::Charging);
    }
    SECTION("while pausing") {
        machine.feed(Event{IsoDcPowerOnEvt{}});
        machine.feed(Event{EventKind::PauseSession});
        REQUIRE(machine.get_current_state_id() == StateId::Paused);
    }
    SECTION("while stopping") {
        machine.feed(Event{IsoDcPowerOnEvt{}});
        machine.feed(Event{EventKind::StopSession});
        REQUIRE(machine.get_current_state_id() == StateId::Stopping);
    }
    REQUIRE(ctx->vars.commanded_cp == ::types::ev_board_support::EvCpState::C);
    const InletLockUpdate unlocked{InletLock::Raw::Unlocked};
    ctx->update_inlet_lock(unlocked);
    fx.mocks.bsp.clear();
    fx.mocks.iso.clear();
    machine.feed(Event{unlocked});
    // The lock fault code reaches the ISO stack before the emergency shutdown sends the last DC_EVStatus.
    const auto& iso = fx.mocks.iso.records;
    const auto lock_fault = std::find(iso.begin(), iso.end(), "set_connector_lock_fault()");
    REQUIRE(lock_fault != iso.end());
    CHECK(std::find(lock_fault, iso.end(), "emergency_shutdown()") != iso.end());
    REQUIRE(fx.mocks.bsp.records.size() >= 2);
    CHECK(std::vector(fx.mocks.bsp.records.begin(), fx.mocks.bsp.records.begin() + 2) ==
          std::vector<std::string>{"set_cp_state(cp_state=B)", "allow_power_on(value=false)"});
    CHECK(machine.get_current_state_id() == StateId::Stopping);
    ctx->publish_inlet_lock();
    const auto fault = nlohmann::json::parse(last_payload_for(fx.sink, fx.topics.everest_to_extern("fault")));
    CHECK(fault.at("reason") == "inlet_lock_failed");
    CHECK(wire_code == (mode == api::ChargeMode::DcIsoD20
                            ? "urn:iso:std:iso:15118:-20:EVTerminationCode:ChargerConnectorLockFault"
                            : "FAILED_ChargerConnectorLockFault"));
}

TEST_CASE("An ISO AC car ends its session when its locked inlet reports Unlocked", "[evctl][transfer][inlet]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->activate_car();
    set_mode(*ctx, api::ChargeMode::AcIso2);
    ctx->vars.iso_session_active = true;
    ctx->inlet_lock = InletLock(std::chrono::seconds(10), [](auto) {});
    ctx->inlet_lock.decide(InletLock::Hook::Plug, InletLock::Policy::LockOnPlug);
    ctx->update_inlet_lock(InletLockUpdate{InletLock::Raw::Locked});
    ctx->set_cp(::types::ev_board_support::EvCpState::C);
    fsm::v2::FSM<StateBase> machine{std::make_unique<Charging>(*ctx, Charging::Entry::CpClosed)};
    const InletLockUpdate unlocked{InletLock::Raw::Unlocked};
    ctx->update_inlet_lock(unlocked);
    machine.feed(Event{unlocked});
    ctx->publish_inlet_lock();
    CHECK(machine.get_current_state_id() == StateId::Stopping);
    CHECK(ctx->vars.commanded_cp == ::types::ev_board_support::EvCpState::C);
    const auto fault = nlohmann::json::parse(last_payload_for(fx.sink, fx.topics.everest_to_extern("fault")));
    CHECK(fault.at("reason") == "inlet_lock_failed");
}

TEST_CASE("PWM wake waits for fresh lock confirmation after bypass", "[evctl][pwm-wake]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->activate_car();
    int locks = 0;
    ctx->inlet_lock = InletLock(std::chrono::seconds(10), [&](auto) { ++locks; });
    ctx->inlet_lock.decide(InletLock::Hook::Plug, InletLock::Policy::None);
    ensure_session(*ctx).selected = api::Selected{api::CarProtocol::IEC61851, api::CarService::AC, {}};
    ChargingPwmPaused pause{*ctx};
    pause.enter();
    CHECK_FALSE(pause.feed(Event{BspMeasurementPayload{50, {}, {}}}).new_state);
    CHECK(locks == 1);
    CHECK_FALSE(ctx->vars.power_allowed);
    const InletLockUpdate locked{InletLock::Raw::Locked};
    ctx->update_inlet_lock(locked);
    const auto resumed = pause.feed(Event{locked}).new_state;
    REQUIRE(resumed);
    CHECK(resumed->get_id() == StateId::Charging);
}

TEST_CASE("A live ISO 15118-20 PWM pause accepts a charger pause", "[evctl][transfer]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ensure_session(*ctx).selected =
        api::Selected{api::CarProtocol::ISO15118_20, api::CarService::AC, api::CarPayment::EIM};
    ctx->vars.iso_session_active = true;
    ChargingPwmPaused pause{*ctx};
    const auto charger_pause = pause.feed(Event{IsoPauseFromChargerEvt{}}).new_state;
    REQUIRE(charger_pause);
    charger_pause->enter();
    const auto state =
        api::deserialize<api::StateReport>(last_payload_for(fx.sink, fx.topics.everest_to_extern("state")));
    CHECK(state.substate == api::Substate::ChargerPaused);
}

TEST_CASE("Basic AC waiting for the inlet lock ends the session without power", "[evctl][ac_basic]") {
    TestFixture fx;
    fx.profile["behaviors"]["inlet_lock"] = "lock_before_power";
    auto ctx = fx.make_ctx();
    std::vector<InletLock::Command> commands;
    ctx->inlet_lock = InletLock(std::chrono::seconds(10), [&](auto command) { commands.push_back(command); });
    Plugged plugged{*ctx};
    REQUIRE_FALSE(plugged.feed(Event{BeginSessionEvt{}}).new_state);
    const Event nominal{BspMeasurementPayload{50, {}, {}}};
    auto basic = plugged.feed(nominal).new_state;
    REQUIRE(basic);
    REQUIRE(basic->get_id() == StateId::AcBasic);
    basic->enter();
    REQUIRE(commands == std::vector{InletLock::Command::Lock});
    REQUIRE_FALSE(basic->feed(nominal).new_state);

    StateBase::ContainerType done;
    SECTION("stop_session") {
        done = basic->feed(Event{EventKind::StopSession}).new_state;
    }
    SECTION("lock failure") {
        const InletLockUpdate failed{InletLockUpdate::Error::LockFailed};
        ctx->update_inlet_lock(failed);
        done = basic->feed(Event{failed}).new_state;
        ctx->publish_inlet_lock();
        const auto fault = nlohmann::json::parse(last_payload_for(fx.sink, fx.topics.everest_to_extern("fault")));
        CHECK(fault.at("type") == "InletLock");
        CHECK(fault.at("reason") == "inlet_lock_failed");
    }
    REQUIRE(done);
    CHECK(done->get_id() == StateId::Done);
    done->enter();
    CHECK_FALSE(ctx->vars.power_allowed);
    CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=true)"));
    CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=C)"));
}
