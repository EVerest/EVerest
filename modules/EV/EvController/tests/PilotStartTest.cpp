// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "../main/EvCtlRuntime.hpp"
#include "../main/IsoSession.hpp"
#include "../main/states/BcbToggling.hpp"
#include "../main/states/ChargerFault.hpp"
#include "../main/states/Charging.hpp"
#include "../main/states/ChargingPwmPaused.hpp"
#include "../main/states/Disabled.hpp"
#include "../main/states/Done.hpp"
#include "../main/states/Faulted.hpp"
#include "../main/states/Paused.hpp"
#include "../main/states/Plugged.hpp"
#include "../main/states/SlacMatching.hpp"
#include "../main/states/Stopping.hpp"
#include "../main/states/Unplugged.hpp"
#include "../main/states/V2GNegotiating.hpp"
#include "TestFixture.hpp"
#include <array>
#include <everest/util/fsm/fsm.hpp>
#include <everest_api_types/ev_controller/codec.hpp>
#include <iso15118/ev/session/sap_offer.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

using namespace module;
using namespace module::test;
namespace api = everest::lib::API::V1_0::types::ev_controller;
using Pilot = ::types::board_support_common::Event;

namespace {
Event tagged(EventPayload payload, std::uint32_t session) {
    Event event{std::move(payload)};
    event.iso_session = session;
    return event;
}

void connect_inlet_lock(FsmContext& ctx) {
    ctx.inlet_lock = InletLock({}, [&](auto command) {
        ctx.inlet_lock.feedback(command == InletLock::Command::Lock ? InletLock::Raw::Locked
                                                                    : InletLock::Raw::Unlocked);
    });
}

Event pilot_event(Pilot pilot) {
    ::types::board_support_common::BspEvent bsp{};
    bsp.event = pilot;
    return Event{BspEventPayload{bsp}};
}

void drain(TestFixture& fx, fsm::v2::FSM<StateBase>& machine) {
    while (!fx.timer.enqueued_events.empty()) {
        auto ev = std::move(fx.timer.enqueued_events.front());
        fx.timer.enqueued_events.erase(fx.timer.enqueued_events.begin());
        machine.feed(std::move(ev));
    }
}

template <typename Deliver>
void finish_dc_for_charger_restart(fsm::v2::FSM<StateBase>& machine, const Deliver& deliver, bool acknowledge_stop) {
    deliver(Event{BspMeasurementPayload{5, {}, {}}});
    deliver(Event{SlacStatePayload{"MATCHED"}});
    deliver(tagged(IsoNegotiationEvt{IsoMilestone::SessionEstablished}, 1));
    deliver(tagged(
        IsoNegotiationEvt{api::Selected{api::CarProtocol::ISO15118_2, api::CarService::DC, api::CarPayment::EIM}}, 1));
    deliver(tagged(IsoNegotiationEvt{IsoMilestone::PowerReady}, 1));
    deliver(tagged(IsoDcPowerOnEvt{}, 1));
    REQUIRE(machine.get_current_state_id() == StateId::Charging);
    deliver(pilot_event(Pilot::PowerOn));
    deliver(tagged(IsoStopFromChargerEvt{}, 1));
    deliver(tagged(IsoPowerDeliveryStoppedEvt{}, 1));
    if (acknowledge_stop)
        deliver(tagged(IsoNegotiationEvt{IsoMilestone::SessionStopAcknowledged}, 1));
    deliver(tagged(IsoV2GFinishedEvt{}, 1));
    deliver(pilot_event(Pilot::PowerOff));
    REQUIRE(machine.get_current_state_id() == StateId::Plugged);
}

template <class State> StateBase::ContainerType make_state(FsmContext& ctx) {
    return std::make_unique<State>(ctx);
}

constexpr std::array session_states{
    make_state<Plugged>,
    make_state<SlacMatching>,
    make_state<V2GNegotiating>,
    make_state<BcbToggling>,
    make_state<Charging>,
    make_state<ChargingPwmPaused>,
    make_state<Paused>,
    make_state<Stopping>,
    +[](FsmContext& ctx) -> StateBase::ContainerType { return std::make_unique<Done>(ctx, false); }};
} // namespace

TEST_CASE("EvController pilot A B or C presence edge starts a plugged session",
          "[evctl][pilot-start][state_machine_startup_and_plug]") {
    const auto pilot = GENERATE(Pilot::A, Pilot::B, Pilot::C);
    TestFixture fx;
    auto ctx = fx.make_ctx();
    Unplugged state(*ctx);
    state.enter();
    auto result = state.feed(pilot_event(pilot));
    REQUIRE(result.new_state);
    CHECK(result.new_state->get_id() == StateId::Plugged);
}

TEST_CASE("Pilot D followed by A B or C starts one session", "[evctl][pilot-d-start]") {
    const auto pilot = GENERATE(Pilot::A, Pilot::B, Pilot::C);
    TestFixture fx;
    auto ctx = fx.make_ctx();
    fsm::v2::FSM<StateBase> machine{std::make_unique<Unplugged>(*ctx)};
    machine.feed(pilot_event(Pilot::D));
    REQUIRE(ctx->pilot_present);
    REQUIRE(machine.get_current_state_id() == StateId::Unplugged);
    machine.feed(pilot_event(pilot));
    drain(fx, machine);
    REQUIRE(machine.get_current_state_id() == StateId::Plugged);
    CHECK(ctx->vars.session.has_value());
}

TEST_CASE("EvController pilot start resets SLAC before matching",
          "[evctl][pilot-start][state_machine_startup_and_plug]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->pending_car = merge_patch(ctx->pending_car, car_patch("ISO15118_2", "DC"));
    fsm::v2::FSM<StateBase> machine{std::make_unique<Unplugged>(*ctx)};
    REQUIRE(fx.mocks.slac.records == std::vector<std::string>{"reset()"});
    machine.feed(pilot_event(Pilot::A));
    REQUIRE(fx.timer.enqueued_events.size() == 1);
    machine.feed(fx.timer.enqueued_events.front());
    BspMeasurementPayload measurement{};
    measurement.cp_pwm_duty_cycle = 5;
    machine.feed(Event{measurement});
    CHECK(machine.get_current_state_id() == StateId::SlacMatching);
    CHECK(fx.mocks.slac.records == std::vector<std::string>{"reset()", "trigger_matching()"});
}

TEST_CASE("EvController pilot faults abort each session in order",
          "[evctl][pilot-start][state_machine_startup_and_plug]") {
    for (auto make : session_states) {
        for (auto pilot : {Pilot::E, Pilot::F}) {
            TestFixture fx;
            auto ctx = fx.make_ctx();
            set_mode(*ctx, api::ChargeMode::DcIso2);
            ctx->vars.bcb_remaining = 6;
            fsm::v2::FSM<StateBase> machine{make(*ctx)};
            INFO(static_cast<int>(machine.get_current_state_id()) << " pilot " << static_cast<int>(pilot));
            if (machine.get_current_state_id() == StateId::Charging) {
                REQUIRE(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=C)"));
            }
            fx.mocks.iso.clear();
            fx.mocks.bsp.clear();
            fx.mocks.slac.clear();
            std::vector<std::string> calls;
            ctx->peer_actions.iso.abort_charging = [&] {
                fx.mocks.iso.call_abort_charging();
                calls.push_back(fx.mocks.iso.records.back());
            };
            ctx->peer_actions.bsp.allow_power_on = [&](bool on) {
                fx.mocks.bsp.call_allow_power_on(on);
                calls.push_back(fx.mocks.bsp.records.back());
            };
            ctx->peer_actions.bsp.set_cp = [&](::types::ev_board_support::EvCpState cp) {
                fx.mocks.bsp.call_set_cp_state(cp);
                calls.push_back(fx.mocks.bsp.records.back());
            };
            ctx->peer_actions.slac.reset = [&] {
                fx.mocks.slac.call_reset();
                calls.push_back(fx.mocks.slac.records.back());
            };
            machine.feed(pilot_event(pilot));
            CHECK(machine.get_current_state_id() == StateId::ChargerFault);
            CHECK(calls == std::vector<std::string>{"abort_charging()", "allow_power_on(value=false)",
                                                    "set_cp_state(cp_state=B)", "reset()"});
        }
    }
}

TEST_CASE("EvController pilot faults stop power and report a charger fault",
          "[evctl][pilot-start][state_machine_startup_and_plug]") {
    const auto make = GENERATE(make_state<Charging>, make_state<Plugged>, make_state<SlacMatching>);
    const auto pilot = GENERATE(Pilot::E, Pilot::F);
    TestFixture fx;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::DcIso2);
    fsm::v2::FSM<StateBase> machine{make(*ctx)};
    fx.mocks.bsp.clear();
    fx.sink.clear();

    machine.feed(pilot_event(pilot));

    REQUIRE(machine.get_current_state_id() == StateId::ChargerFault);
    CHECK(fx.mocks.bsp.records.front() == "allow_power_on(value=false)");
    CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=true)"));
    const auto fault_topic = fx.topics.everest_to_extern("fault");
    REQUIRE(topic_recorded(fx.sink, fault_topic));
    const auto report = api::deserialize<api::FaultReport>(payload_for(fx.sink, fault_topic));
    CHECK(report.type == api::FaultType::ChargerFault);
    REQUIRE(report.message.has_value());
    CHECK(value_of(report.message) == (pilot == Pilot::E ? "pilot E" : "pilot F"));
}

TEST_CASE("EvController pilot fault before a pending start enters ChargerFault",
          "[evctl][pilot-start][state_machine_startup_and_plug]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->pilot_present = true;
    fsm::v2::FSM<StateBase> machine{std::make_unique<Unplugged>(*ctx)};
    fx.sink.clear();

    machine.feed(pilot_event(Pilot::F));
    drain(fx, machine);

    REQUIRE(machine.get_current_state_id() == StateId::ChargerFault);
    CHECK(ctx->pilot_present);
    CHECK(topic_recorded(fx.sink, fx.topics.everest_to_extern("fault")));
}

TEST_CASE("EvController charger fault recovers on A with a fresh session",
          "[evctl][pilot-start][state_machine_startup_and_plug]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->pending_car = merge_patch(
        ctx->pending_car,
        api::CarProfilePatch{{{"protocols", {"IEC61851"}},
                              {"services", {"AC"}},
                              {"ac", {{"max_current_a", 12.0}, {"charging_current_a", 12.0}, {"phases", 1}}}}});
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    const auto old_begin = fx.timer.enqueued_events.back();
    set_mode(*ctx, api::ChargeMode::DcIso2);
    ctx->vars.abort_on_stop = true;
    ctx->vars.resume_awaiting_pwm = true;
    machine.feed(pilot_event(Pilot::E));
    REQUIRE(machine.get_current_state_id() == StateId::ChargerFault);
    machine.feed(pilot_event(Pilot::A));
    REQUIRE(machine.get_current_state_id() == StateId::Plugged);
    CHECK_FALSE(ctx->vars.session);
    CHECK_FALSE(ctx->vars.abort_on_stop);
    CHECK_FALSE(ctx->vars.resume_awaiting_pwm);
    REQUIRE(fx.timer.enqueued_events.size() == 2);
    machine.feed(old_begin);
    CHECK_FALSE(ctx->vars.session);
    machine.feed(fx.timer.enqueued_events.back());
    REQUIRE(ctx->vars.session);
    CHECK_FALSE(ctx->vars.session->selected);
    CHECK(ctx->vars.charging_current_a == 12.0f);
    CHECK_FALSE(ctx->vars.three_phases);
}

TEST_CASE("EvController charger fault recovers only within the running PWM window",
          "[evctl][pilot-start][state_machine_startup_and_plug]") {
    const auto duty = GENERATE(0.0f, 4.0f, 4.1f, 50.0f, 96.9f, 97.0f, 100.0f);
    TestFixture fx;
    auto ctx = fx.make_ctx();
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    set_mode(*ctx, api::ChargeMode::DcIso2);
    machine.feed(pilot_event(Pilot::F));
    REQUIRE(machine.get_current_state_id() == StateId::ChargerFault);
    BspMeasurementPayload measurement{};
    measurement.cp_pwm_duty_cycle = duty;
    machine.feed(Event{measurement});
    if (duty > 4.0f && duty < 97.0f) {
        REQUIRE(machine.get_current_state_id() == StateId::Plugged);
        CHECK_FALSE(ctx->vars.session);
        REQUIRE(fx.timer.enqueued_events.size() == 2);
        machine.feed(fx.timer.enqueued_events.back());
        REQUIRE(ctx->vars.session);
        CHECK_FALSE(ctx->vars.session->selected);
    } else {
        CHECK(machine.get_current_state_id() == StateId::ChargerFault);
        CHECK(fx.timer.enqueued_events.size() == 1);
    }
}

TEST_CASE("EvController pilot disconnect unplugs every connected state",
          "[evctl][pilot-start][state_machine_startup_and_plug]") {
    std::vector states(session_states.begin(), session_states.end());
    states.push_back(make_state<ChargerFault>);
    states.push_back(make_state<Faulted>);
    for (auto make : states) {
        TestFixture fx;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ctx->vars.bcb_remaining = 6;
        fsm::v2::FSM<StateBase> machine{make(*ctx)};
        ctx->pilot_present = true;
        INFO(static_cast<int>(machine.get_current_state_id()));
        machine.feed(pilot_event(Pilot::Disconnected));
        CHECK(machine.get_current_state_id() == StateId::Unplugged);
        CHECK_FALSE(ctx->vars.session);
    }
}

TEST_CASE("EvController charger fault honors lifecycle commands",
          "[evctl][pilot-start][state_machine_startup_and_plug]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    fsm::v2::FSM<StateBase> machine{std::make_unique<ChargerFault>(*ctx)};
    SECTION("query state") {
        fx.sink.clear();
        machine.feed(Event{QueryStateCmd{}});
        CHECK(nlohmann::json::parse(payload_for(fx.sink, fx.topics.everest_to_extern("state"))) ==
              nlohmann::json{{"state", "Faulted"}, {"substate", "ChargerFault"}});
    }
    SECTION("disable") {
        machine.feed(Event{DisableCmd{}});
        CHECK(machine.get_current_state_id() == StateId::Disabled);
    }
    SECTION("session commands are rejected") {
        fx.sink.clear();
        machine.feed(Event{StopSessionCmd{}});
        CHECK(machine.get_current_state_id() == StateId::ChargerFault);
        const auto ack = payload_for(fx.sink, fx.topics.everest_to_extern("command_ack"));
        CHECK(ack.find("\"stop_session\"") != std::string::npos);
        CHECK(ack.find("\"Rejected\"") != std::string::npos);
        CHECK(ack.find("\"charger fault\"") != std::string::npos);
    }
}

TEST_CASE("EvController repeated pilot faults have no further effects",
          "[evctl][pilot-start][state_machine_startup_and_plug]") {
    const auto first_fault = GENERATE(Pilot::E, Pilot::F);
    TestFixture fx;
    auto ctx = fx.make_ctx();
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    machine.feed(pilot_event(first_fault));
    REQUIRE(machine.get_current_state_id() == StateId::ChargerFault);
    fx.mocks.iso.clear();
    fx.mocks.bsp.clear();
    fx.mocks.slac.clear();
    for (auto pilot : {Pilot::E, Pilot::F, Pilot::E, Pilot::F}) {
        machine.feed(pilot_event(pilot));
        CHECK(machine.get_current_state_id() == StateId::ChargerFault);
        CHECK(fx.mocks.iso.records.empty());
        CHECK(fx.mocks.bsp.records.empty());
        CHECK(fx.mocks.slac.records.empty());
    }
}

TEST_CASE("EvController pilot faults work without the optional SLAC peer",
          "[evctl][pilot-start][state_machine_startup_and_plug]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->peer_actions.slac = {};
    fsm::v2::FSM<StateBase> machine{std::make_unique<Unplugged>(*ctx)};
    machine.feed(pilot_event(Pilot::A));
    REQUIRE(machine.get_current_state_id() == StateId::Plugged);
    fx.mocks.bsp.clear();
    fx.mocks.iso.clear();
    machine.feed(pilot_event(Pilot::F));
    CHECK(machine.get_current_state_id() == StateId::ChargerFault);
    CHECK(fx.mocks.bsp.records == std::vector<std::string>{"allow_power_on(value=false)", "set_cp_state(cp_state=B)"});
    CHECK(fx.mocks.iso.records == std::vector<std::string>{"abort_charging()", "cp_state_changed(cp_state=B)"});
    CHECK(fx.mocks.slac.records.empty());
}

TEST_CASE("EvController enable starts only when the pilot is present",
          "[evctl][pilot-start][state_machine_startup_and_plug]") {
    const auto present = GENERATE(false, true);
    TestFixture fx;
    auto ctx = fx.make_ctx();
    fsm::v2::FSM<StateBase> machine{std::make_unique<Disabled>(*ctx)};
    if (present) {
        machine.feed(pilot_event(Pilot::A));
        REQUIRE(machine.get_current_state_id() == StateId::Disabled);
    }
    machine.feed(Event{EnableCmd{}});
    drain(fx, machine);
    CHECK(machine.get_current_state_id() == (present ? StateId::Plugged : StateId::Unplugged));
    CHECK(ctx->vars.session.has_value() == present);
}

TEST_CASE("EvController ignores its own A echo while the pilot is present",
          "[evctl][pilot-start][state_machine_startup_and_plug]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->pilot_present = true;
    Unplugged state(*ctx);
    state.enter();
    REQUIRE(fx.timer.enqueued_events.size() == 1);
    auto result = state.feed(pilot_event(Pilot::A));
    CHECK_FALSE(result.new_state);
    CHECK(fx.timer.enqueued_events.size() == 1);
}

TEST_CASE("EvController tracks pilot presence in every state including Disabled",
          "[evctl][pilot-start][state_machine_startup_and_plug]") {
    const auto pilot = GENERATE(Pilot::A, Pilot::B, Pilot::C, Pilot::D, Pilot::E, Pilot::F, Pilot::Disconnected,
                                Pilot::PowerOn, Pilot::PowerOff);
    const auto was_present = GENERATE(false, true);
    std::vector states(session_states.begin(), session_states.end());
    states.insert(states.end(),
                  {make_state<Disabled>, make_state<Unplugged>, make_state<Faulted>, make_state<ChargerFault>});
    for (auto make : states) {
        TestFixture fx;
        auto ctx = fx.make_ctx();
        ctx->pilot_present = was_present;
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ctx->vars.bcb_remaining = 6;
        ctx->vars.last_fault = api::FaultReport{api::FaultType::Internal, "test", std::nullopt};
        fsm::v2::FSM<StateBase> machine{make(*ctx)};
        INFO(static_cast<int>(machine.get_current_state_id()) << " pilot " << static_cast<int>(pilot));
        machine.feed(pilot_event(pilot));
        const bool expected =
            (pilot == Pilot::E || pilot == Pilot::F || pilot == Pilot::PowerOn || pilot == Pilot::PowerOff)
                ? was_present
                : pilot != Pilot::Disconnected;
        CHECK(ctx->pilot_present == expected);
    }
}

TEST_CASE("EvController disconnect then pilot A starts a fresh session",
          "[evctl][pilot-start][state_machine_startup_and_plug]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    fsm::v2::FSM<StateBase> machine{std::make_unique<Unplugged>(*ctx)};
    machine.feed(pilot_event(Pilot::A));
    drain(fx, machine);
    const auto generation = ctx->vars.plug_generation;
    REQUIRE(machine.get_current_state_id() == StateId::Plugged);
    machine.feed(pilot_event(Pilot::Disconnected));
    drain(fx, machine);
    REQUIRE(machine.get_current_state_id() == StateId::Unplugged);
    REQUIRE_FALSE(ctx->pilot_present);
    machine.feed(pilot_event(Pilot::A));
    drain(fx, machine);
    CHECK(machine.get_current_state_id() == StateId::Plugged);
    CHECK(ctx->vars.plug_generation == generation + 1);
    CHECK(ctx->vars.session.has_value());
}

TEST_CASE("EvController disconnect cancels a queued pilot start",
          "[evctl][pilot-start][state_machine_startup_and_plug]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    fsm::v2::FSM<StateBase> machine{std::make_unique<Disabled>(*ctx)};
    machine.feed(pilot_event(Pilot::A));
    machine.feed(Event{EnableCmd{}});
    REQUIRE(fx.timer.enqueued_events.size() == 1);
    fx.mocks.bsp.clear();
    machine.feed(pilot_event(Pilot::Disconnected));
    drain(fx, machine);
    CHECK(machine.get_current_state_id() == StateId::Unplugged);
    CHECK_FALSE(ctx->vars.session);
    CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=A)"));
    CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=B)"));
}

TEST_CASE("EvController stale BeginSession cannot substitute for a pilot presence edge",
          "[evctl][pilot-start][state_machine_startup_and_plug]") {
    const auto pilot = GENERATE(Pilot::D, Pilot::E, Pilot::F);
    const auto enabling = GENERATE(false, true);
    TestFixture fx;
    auto ctx = fx.make_ctx();
    fsm::v2::FSM<StateBase> machine{std::make_unique<Disabled>(*ctx)};
    if (enabling) {
        machine.feed(pilot_event(Pilot::A));
        machine.feed(Event{EnableCmd{}});
    } else {
        machine.feed(Event{EnableCmd{}});
        machine.feed(pilot_event(Pilot::A));
    }
    REQUIRE(fx.timer.enqueued_events.size() == 1);
    machine.feed(pilot_event(Pilot::Disconnected));
    machine.feed(pilot_event(pilot));
    drain(fx, machine);
    CHECK(machine.get_current_state_id() == StateId::Unplugged);
    CHECK_FALSE(ctx->vars.session);
}

TEST_CASE("EvController initial pilot fault waits for a usable pilot before starting",
          "[evctl][pilot-start][state_machine_startup_and_plug]") {
    const auto fault = GENERATE(Pilot::E, Pilot::F);
    const auto recovery = GENERATE(Pilot::B, Pilot::C);
    const auto enable_after_fault = GENERATE(false, true);
    TestFixture fx;
    auto ctx = fx.make_ctx();
    fsm::v2::FSM<StateBase> machine{std::make_unique<Disabled>(*ctx)};
    if (!enable_after_fault) {
        machine.feed(Event{EnableCmd{}});
    }
    machine.feed(pilot_event(fault));
    CHECK_FALSE(ctx->pilot_present);
    if (enable_after_fault) {
        machine.feed(Event{EnableCmd{}});
    }
    drain(fx, machine);
    CHECK(machine.get_current_state_id() == StateId::Unplugged);
    CHECK_FALSE(ctx->vars.session);
    machine.feed(pilot_event(recovery));
    drain(fx, machine);
    CHECK(machine.get_current_state_id() == StateId::Plugged);
    CHECK(ctx->vars.session.has_value());
}

TEST_CASE("EvController enable with pilot presence avoids a CP A pulse",
          "[evctl][pilot-start][state_machine_startup_and_plug]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    fsm::v2::FSM<StateBase> machine{make_state<Disabled>(*ctx)};
    machine.feed(pilot_event(Pilot::A));
    fx.mocks.bsp.clear();
    machine.feed(Event{EnableCmd{}});
    drain(fx, machine);
    CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=A)"));
    CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=B)"));
    CHECK(ctx->vars.session);
}

TEST_CASE("EvController disabling does not clear world faults", "[evctl][pilot-only]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    transition_to_disabled(*ctx);
    CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "diode_fail"));
    CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "set_rcd_error"));
}

TEST_CASE("Strict AC waits at B until a five percent offer", "[state_machine_slac_and_basic_ac]") {
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_2"};
    fx.profile["behaviors"]["ac_hlc_trigger"] = "five_percent_only";
    auto ctx = fx.make_ctx();
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);
    BspMeasurementPayload measurement{};
    measurement.cp_pwm_duty_cycle = 50;
    machine.feed(Event{measurement});
    REQUIRE(machine.get_current_state_id() == StateId::Plugged);
    CHECK(fx.mocks.slac.records.empty());
    measurement.cp_pwm_duty_cycle = 5;
    machine.feed(Event{measurement});
    CHECK(machine.get_current_state_id() == StateId::SlacMatching);
}

TEST_CASE("Ending a strict AC wait reports the latched reason once", "[state_machine_no_common_mode_outcomes]") {
    const bool unplug = GENERATE(false, true);
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_2"};
    fx.profile["behaviors"]["ac_hlc_trigger"] = "five_percent_only";
    auto ctx = fx.make_ctx();
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);
    machine.feed(Event{BspMeasurementPayload{50, {}, {}}});
    ctx->set_behaviors({{{"ac_hlc_trigger", "nominal_or_fallback"}}});
    machine.feed(unplug ? pilot_event(Pilot::Disconnected) : Event{StopSessionCmd{}});
    const auto reason = fx.topics.everest_to_extern("no_common_mode");
    REQUIRE(topic_recorded(fx.sink, reason));
    CHECK(nlohmann::json::parse(payload_for(fx.sink, reason))["reason"] == "no HLC offer");
    CHECK(nlohmann::json::parse(last_payload_for(fx.sink, fx.topics.everest_to_extern("state")))["state"] ==
          (unplug ? "Unplugged" : "NoCommonMode"));
    machine.feed(pilot_event(Pilot::Disconnected));
    CHECK(std::count_if(fx.sink.records.begin(), fx.sink.records.end(),
                        [&](const auto& record) { return record.first == reason; }) == 1);
}

TEST_CASE("SLAC failure uses listed basic AC only on nominal PWM", "[state_machine_slac_and_basic_ac]") {
    const int seconds = GENERATE(0, 3, 20);
    const int duty = GENERATE(5, 50);
    const bool plc = GENERATE(false, true);
    const bool basic = GENERATE(false, true);
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_2"};
    if (basic)
        fx.profile["protocols"].push_back("IEC61851");
    fx.profile["behaviors"]["slac_fallback_s"] = seconds;
    auto ctx = fx.make_ctx();
    ctx->peer_actions.slac.present = plc;
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);
    machine.feed(Event{BspMeasurementPayload{static_cast<float>(duty), {}, {}}});
    drain(fx, machine);
    if (seconds == 0)
        CHECK(fx.mocks.slac.records.empty());
    if (seconds && plc) {
        REQUIRE(machine.get_current_state_id() == StateId::SlacMatching);
        machine.feed(Event{SlacStatePayload{"MATCHING"}});
        machine.feed(Event{SlacStatePayload{"UNMATCHED"}});
        REQUIRE(fx.timer.state_timer_arms == std::vector<std::chrono::milliseconds>{std::chrono::seconds(seconds)});
        machine.feed(Event{StateDeadlineEvt{}});
    }
    if (basic && duty == 50) {
        REQUIRE(nlohmann::json::parse(last_payload_for(fx.sink, fx.topics.everest_to_extern("state")))["state"] ==
                "AcBasic");
        const auto selected = fx.topics.everest_to_extern("selected");
        CHECK(nlohmann::json::parse(payload_for(fx.sink, selected)) ==
              nlohmann::json::parse(R"({"protocol":"IEC61851","service":"AC","payment":null})"));
        machine.feed(Event{BspMeasurementPayload{0, {}, {}}});
        REQUIRE(machine.get_current_state_id() == StateId::Plugged);
        drain(fx, machine);
        machine.feed(Event{BspMeasurementPayload{50, {}, {}}});
        machine.feed(Event{BspMeasurementPayload{50, {}, {}}});
        REQUIRE(machine.get_current_state_id() == StateId::Charging);
        CHECK(std::count_if(fx.sink.records.begin(), fx.sink.records.end(),
                            [&](const auto& record) { return record.first == selected; }) == 2);
    } else {
        const auto reason = fx.topics.everest_to_extern("no_common_mode");
        REQUIRE(topic_recorded(fx.sink, reason));
        CHECK(nlohmann::json::parse(payload_for(fx.sink, reason))["reason"] == "SLAC failed");
    }
}

TEST_CASE("An AC charge parameter response holds CP B",
          "[state_machine_iso_15118_20_selection][state_machine_iso_15118_2_and_din_selection]") {
    const auto mode = GENERATE(api::ChargeMode::AcIsoD20, api::ChargeMode::AcIso2);
    TestFixture fx;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, mode);
    ctx->set_cp(::types::ev_board_support::EvCpState::B);
    fsm::v2::FSM<StateBase> machine{std::make_unique<V2GNegotiating>(*ctx)};
    machine.feed(Event{IsoNegotiationEvt{IsoMilestone::PowerReady}});
    CHECK(machine.get_current_state_id() == StateId::V2GNegotiating);
    CHECK(ctx->vars.commanded_cp == ::types::ev_board_support::EvCpState::B);
}

TEST_CASE("A fixed protocol miss waits for teardown and uses the current PWM", "[state_machine_iso_selection]") {
    const auto reason = GENERATE(api::MismatchReason::NoCommonProtocol, api::MismatchReason::NoCommonService,
                                 api::MismatchReason::NoCommonPayment);
    const bool basic = GENERATE(false, true);
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_20", "ISO15118_2", "IEC61851"};
    auto ctx = fx.make_ctx();
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);
    machine.feed(Event{BspMeasurementPayload{5, {}, {}}});
    machine.feed(Event{SlacStatePayload{"MATCHED"}});
    machine.feed(Event{IsoNegotiationEvt{reason}});
    REQUIRE(machine.get_current_state_id() == StateId::V2GNegotiating);
    machine.feed(Event{BspMeasurementPayload{basic ? 50.f : 5.f, {}, {}}});
    machine.feed(Event{IsoV2GFinishedEvt{}});
    CHECK(machine.get_current_state_id() == (basic ? StateId::AcBasic : StateId::NoCommonMode));
    CHECK(std::count_if(fx.mocks.iso.records.begin(), fx.mocks.iso.records.end(),
                        [](const auto& r) { return r.find("start_charging(") == 0; }) == 1);
    if (!basic)
        CHECK(api::deserialize<api::NoCommonMode>(payload_for(fx.sink, fx.topics.everest_to_extern("no_common_mode")))
                  .reason == reason);
}

TEST_CASE("An accepted selection gates AC Start and DC CableCheck", "[state_machine_iso_selection]") {
    const auto protocol =
        GENERATE(api::CarProtocol::ISO15118_20, api::CarProtocol::ISO15118_2, api::CarProtocol::DIN70121);
    const bool ac = protocol != api::CarProtocol::DIN70121 && GENERATE(false, true);
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_20", "ISO15118_2", "DIN70121"};
    fx.profile["services"] = {"DC", "AC"};
    fx.profile["behaviors"]["inlet_lock"] = "lock_before_power";
    auto ctx = fx.make_ctx();
    std::vector<InletLock::Command> commands;
    ctx->inlet_lock = InletLock(std::chrono::seconds(10), [&](auto cmd) { commands.push_back(cmd); });
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);
    machine.feed(Event{BspMeasurementPayload{5, {}, {}}});
    machine.feed(Event{SlacStatePayload{"MATCHED"}});
    const auto service = ac ? api::CarService::AC : api::CarService::DC;
    api::Selected selected{protocol, service, api::CarPayment::EIM};
    machine.feed(Event{IsoNegotiationEvt{selected}});
    const auto topic = fx.topics.everest_to_extern("selected");
    CHECK(nlohmann::json::parse(payload_for(fx.sink, topic)) == nlohmann::json::parse(serialize(selected)));
    machine.feed(Event{IsoNegotiationEvt{IsoMilestone::PowerReady}});
    REQUIRE(commands == std::vector<InletLock::Command>{InletLock::Command::Lock});
    REQUIRE(ctx->vars.commanded_cp == ::types::ev_board_support::EvCpState::B);
    CHECK_FALSE(contains_substr(fx.mocks.iso.records, "permit_ac_start()"));
    InletLockUpdate locked{InletLock::Raw::Locked};
    ctx->update_inlet_lock(locked);
    machine.feed(Event{locked});
    if (ac) {
        CHECK(contains_substr(fx.mocks.iso.records, "permit_ac_start()"));
        CHECK(ctx->vars.commanded_cp == ::types::ev_board_support::EvCpState::B);
        machine.feed(Event{IsoNegotiationEvt{IsoMilestone::PowerDeliveryStartSent}});
    } else {
        CHECK(ctx->vars.commanded_cp == ::types::ev_board_support::EvCpState::C);
        REQUIRE(machine.get_current_state_id() == StateId::V2GNegotiating);
        machine.feed(Event{IsoDcPowerOnEvt{}});
    }
    REQUIRE(machine.get_current_state_id() == StateId::Charging);
    CHECK(ctx->vars.ac_transfer() == ac);
    CHECK(ctx->vars.iso20() == (protocol == api::CarProtocol::ISO15118_20));
    CHECK(ctx->vars.commanded_cp == ::types::ev_board_support::EvCpState::C);
}

TEST_CASE("AC selection failure leaves no AC draw on the board when it releases the inlet",
          "[state_machine_no_common_mode_outcomes]") {
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_2"};
    fx.profile["services"] = {"AC"};
    fx.profile["behaviors"]["slac_fallback_s"] = 0;
    auto ctx = fx.make_ctx();
    std::vector<InletLock::Command> commands;
    ctx->inlet_lock = InletLock({}, [&](auto command) { commands.push_back(command); });
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);

    machine.feed(Event{BspMeasurementPayload{5, {}, {}}});
    REQUIRE(machine.get_current_state_id() == StateId::NoCommonMode);
    CHECK(ctx->vars.applied_ac_current_a.value_or(0) == 0);
    CHECK(commands == std::vector<InletLock::Command>{InletLock::Command::Lock, InletLock::Command::Unlock});
}

TEST_CASE("DC SLAC failure holds the inlet until measured safe voltage", "[state_machine_no_common_mode_outcomes]") {
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_2"};
    fx.profile["services"] = {"DC"};
    fx.profile["behaviors"]["slac_fallback_s"] = 0;
    auto ctx = fx.make_ctx();
    std::vector<InletLock::Command> commands;
    ctx->inlet_lock = InletLock({}, [&](auto cmd) { commands.push_back(cmd); });
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);
    machine.feed(Event{BspMeasurementPayload{5, {}, {}}});
    REQUIRE(machine.get_current_state_id() == StateId::NoCommonMode);
    CHECK(commands == std::vector<InletLock::Command>{InletLock::Command::Lock});

    const auto measure = [&](float voltage) {
        const Event ev{api::SetPresentValuesParams{voltage, {}}};
        EvCtlRuntime::apply_passthrough_vars(*ctx, ev);
        machine.feed(ev);
    };
    measure(60);
    CHECK(commands == std::vector<InletLock::Command>{InletLock::Command::Lock});
    measure(59);
    CHECK(commands == std::vector<InletLock::Command>{InletLock::Command::Lock, InletLock::Command::Unlock});
}

TEST_CASE("A selection phase is visible on query and a rejected AC voltage stops",
          "[state_machine_iso_15118_20_selection][state_machine_iso_15118_2_and_din_selection]") {
    const auto phases =
        GENERATE(std::vector<api::Substate>{api::Substate::Auth20, api::Substate::Discovery20, api::Substate::Detail20},
                 std::vector<api::Substate>{api::Substate::Discovery2, api::Substate::Payment2,
                                            api::Substate::CertificateProbe, api::Substate::Payment2});
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_20", "ISO15118_2", "DIN70121", "IEC61851"};
    fx.profile["services"] = {"DC", "AC"};
    fx.profile["payment"] = {"Contract", "EIM"};
    fx.profile["behaviors"]["at_target"] = "stop";
    auto ctx = fx.make_ctx();
    std::vector<InletLock::Command> commands;
    ctx->inlet_lock = InletLock({}, [&](auto command) { commands.push_back(command); });
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);
    machine.feed(Event{BspMeasurementPayload{5, {}, {}}});
    machine.feed(Event{SlacStatePayload{"MATCHED"}});
    for (auto phase : phases) {
        machine.feed(Event{IsoNegotiationEvt{phase}});
        machine.feed(Event{QueryStateCmd{}});
        const auto report =
            api::deserialize<api::StateReport>(last_payload_for(fx.sink, fx.topics.everest_to_extern("state")));
        CHECK(report.substate == phase);
    }
    machine.feed(Event{IsoNegotiationEvt{IsoMilestone::VoltageRejected}});
    REQUIRE(machine.get_current_state_id() == StateId::Stopping);
    machine.feed(Event{IsoV2GFinishedEvt{}});
    REQUIRE(machine.get_current_state_id() == StateId::Done);
    machine.feed(pilot_input(types::board_support_common::Event::PowerOff));
    CHECK_FALSE(topic_recorded(fx.sink, fx.topics.everest_to_extern("selected")));
    REQUIRE(commands == std::vector<InletLock::Command>{InletLock::Command::Lock, InletLock::Command::Unlock});
    ctx->update_inlet_lock(InletLockUpdate{InletLock::Raw::Unlocked});
    CHECK(ctx->inlet_lock.removal_permitted());
}

TEST_CASE("PWM already queued at plug uses the frozen car parameters", "[state_machine_startup_and_plug]") {
    TestFixture fx;
    fx.profile["protocols"] = {"IEC61851"};
    fx.profile["ac"]["charging_current_a"] = 11;
    auto ctx = fx.make_ctx();
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    machine.feed(Event{BspMeasurementPayload{50, {}, {}}});
    drain(fx, machine);
    REQUIRE(machine.get_current_state_id() == StateId::AcBasic);
    CHECK(ctx->vars.charging_current_a == 11);
}

TEST_CASE("DC selection teardown requires an explicit end and a fresh safe inlet voltage",
          "[state_machine_no_common_mode_outcomes]") {
    const bool acknowledged = GENERATE(false, true);
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_2"};
    fx.profile["services"] = {"DC"};
    auto ctx = fx.make_ctx();
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);
    machine.feed(Event{BspMeasurementPayload{5, {}, {}}});
    machine.feed(Event{SlacStatePayload{"MATCHED"}});
    const auto feed = [&](const Event& event) {
        EvCtlRuntime::apply_passthrough_vars(*ctx, event);
        machine.feed(event);
    };
    feed(Event{IsoNegotiationEvt{IsoMilestone::SessionEstablished}});
    feed(Event{IsoNegotiationEvt{api::MismatchReason::NoCommonPayment}});
    feed(Event{api::SetPresentValuesParams{60, {}}});
    if (acknowledged)
        feed(Event{IsoNegotiationEvt{IsoMilestone::SessionStopAcknowledged}});
    feed(Event{IsoV2GFinishedEvt{}});
    REQUIRE(machine.get_current_state_id() == StateId::NoCommonMode);
    CHECK_FALSE(ctx->inlet_lock.removal_permitted());
    feed(Event{api::SetPresentValuesParams{59, {}}});
    CHECK(ctx->inlet_lock.removal_permitted() == acknowledged);
}

TEST_CASE("Only an early DC plug lock gets one retry", "[state_machine_startup_and_plug]") {
    const bool dc = GENERATE(false, true);
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_2"};
    fx.profile["services"] = {dc ? "DC" : "AC"};
    auto ctx = fx.make_ctx();
    std::vector<InletLock::Command> commands;
    ctx->inlet_lock = InletLock(std::chrono::seconds(1), [&](auto c) { commands.push_back(c); });
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);
    const Event failure{InletLockUpdate{InletLockUpdate::Error::LockFailed}};
    EvCtlRuntime::apply_passthrough_vars(*ctx, failure);
    machine.feed(failure);
    if (dc) {
        REQUIRE(std::count(commands.begin(), commands.end(), InletLock::Command::Lock) == 2);
        EvCtlRuntime::apply_passthrough_vars(*ctx, failure);
        machine.feed(failure);
    }
    CHECK(machine.get_current_state_id() == StateId::Done);
    CHECK(std::count(commands.begin(), commands.end(), InletLock::Command::Lock) == (dc ? 2 : 1));
}

TEST_CASE("EvController releases a Combo inlet on an AC rig after the lock fails before the first offer",
          "[evctl][inlet]") {
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_2", "IEC61851"};
    fx.profile["services"] = {"DC", "AC"};
    auto ctx = fx.make_ctx();
    std::vector<InletLock::Command> commands;
    ctx->inlet_lock = InletLock(std::chrono::seconds(3), [&](auto command) { commands.push_back(command); });
    fsm::v2::FSM<StateBase> machine{std::make_unique<Unplugged>(*ctx)};
    const auto feed = [&](const Event& event) {
        EvCtlRuntime::apply_passthrough_vars(*ctx, event);
        machine.feed(event);
    };
    feed(pilot_event(Pilot::A));
    drain(fx, machine);
    feed(Event{InletLockUpdate{InletLock::Raw::Unlocked}});
    feed(Event{InletLockUpdate{InletLockUpdate::Error::LockFailed}});
    REQUIRE(machine.get_current_state_id() == StateId::Done);
    CHECK(nlohmann::json::parse(last_payload_for(fx.sink, fx.topics.everest_to_extern("fault"))).at("reason") ==
          "inlet_lock_failed");
    CHECK_FALSE(ctx->vars.power_allowed);
    if (GENERATE(false, true))
        feed(Event{InletLockUpdate{InletLockUpdate::Error::LockCleared}});
    feed(pilot_event(Pilot::PowerOff));
    feed(Event{BspMeasurementPayload{53, {}, {}}});
    REQUIRE(commands == std::vector{InletLock::Command::Lock});
    feed(Event{sample_inlet_voltage(0)});
    REQUIRE(commands == std::vector{InletLock::Command::Lock, InletLock::Command::Unlock});
    CHECK_FALSE(ctx->inlet_lock.removal_permitted());
    feed(Event{InletLockUpdate{InletLock::Raw::Unlocked}});
    REQUIRE(ctx->inlet_lock.removal_permitted());
    CHECK(machine.get_current_state_id() == StateId::Done);
    feed(pilot_event(Pilot::Disconnected));
    CHECK(machine.get_current_state_id() == StateId::Unplugged);
}

TEST_CASE("Basic AC can start on a single nominal PWM observation", "[state_machine_slac_and_basic_ac]") {
    TestFixture fx;
    fx.profile["protocols"] = {"IEC61851"};
    auto ctx = fx.make_ctx();
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);
    machine.feed(Event{BspMeasurementPayload{50, {}, {}}});
    REQUIRE(machine.get_current_state_id() == StateId::AcBasic);
    REQUIRE_FALSE(fx.timer.state_timer_arms.empty());
    machine.feed(Event{StateDeadlineEvt{}});
    REQUIRE(machine.get_current_state_id() == StateId::Charging);
}

TEST_CASE("EvController builds the SAP offer using the latest pilot at SLAC match", "[evctl][pilot-offer]") {
    const float initial_duty = GENERATE(5.f, 50.f, 100.f);
    const float match_duty = GENERATE(5.f, 50.f, 100.f);
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_20", "IEC61851", "ISO15118_2"};
    fx.profile["services"] = {"DC", "AC"};
    auto ctx = fx.make_ctx();
    std::vector<std::string> namespaces;
    ctx->peer_actions.iso.start_charging = [&](const CarProfile& car, car_api::ProtocolFault) {
        for (const auto& protocol : iso15118::ev::session::build_sap_offer({IsoSession::preferences_for(car)}))
            namespaces.push_back(protocol.entry.protocol_namespace);
        return true;
    };
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);
    machine.feed(Event{BspMeasurementPayload{initial_duty, {}, {}}});
    REQUIRE(machine.get_current_state_id() == StateId::SlacMatching);
    machine.feed(Event{BspMeasurementPayload{match_duty, {}, {}}});
    machine.feed(Event{SlacStatePayload{"MATCHED"}});
    std::vector<std::string> expected;
    if (match_duty == 5)
        expected.push_back(iso15118::ISO20_DC_PROTOCOL_NAMESPACE);
    expected.push_back(iso15118::ISO20_AC_PROTOCOL_NAMESPACE);
    if (match_duty != 50)
        expected.push_back(iso15118::ISO2_NAMESPACE);
    CHECK(namespaces == expected);
}

TEST_CASE("A car offering DIN and basic AC needs an eligible protocol at match", "[evctl][pilot-offer]") {
    const float match_duty = GENERATE(50.f, 100.f);
    TestFixture fx;
    fx.profile["protocols"] = {"DIN70121", "IEC61851"};
    fx.profile["services"] = {"DC", "AC"};
    auto ctx = fx.make_ctx();
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);
    machine.feed(Event{BspMeasurementPayload{5, {}, {}}});
    REQUIRE(machine.get_current_state_id() == StateId::SlacMatching);
    machine.feed(Event{BspMeasurementPayload{match_duty, {}, {}}});
    machine.feed(Event{SlacStatePayload{"MATCHED"}});
    CHECK(machine.get_current_state_id() == (match_duty == 50 ? StateId::AcBasic : StateId::NoCommonMode));
}

TEST_CASE("DC precharge retains the lock decision made before CableCheck", "[evctl][start-handoff]") {
    using Cp = types::ev_board_support::EvCpState;
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_2"};
    fx.profile["services"] = {"DC"};
    fx.profile["behaviors"]["inlet_lock"] = "none";
    auto ctx = fx.make_ctx();
    std::vector<InletLock::Command> commands;
    ctx->inlet_lock = InletLock(std::chrono::seconds(10), [&](auto command) { commands.push_back(command); });
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);
    machine.feed(Event{BspMeasurementPayload{5, {}, {}}});
    machine.feed(Event{SlacStatePayload{"MATCHED"}});
    machine.feed(Event{
        IsoNegotiationEvt{api::Selected{api::CarProtocol::ISO15118_2, api::CarService::DC, api::CarPayment::EIM}}});
    machine.feed(Event{IsoNegotiationEvt{IsoMilestone::PowerReady}});
    REQUIRE(ctx->vars.commanded_cp == Cp::C);
    ctx->set_behaviors({{{"inlet_lock", "lock_before_power"}}});
    machine.feed(Event{IsoDcPowerOnEvt{}});
    CHECK(commands.empty());
    CHECK(ctx->vars.commanded_cp == Cp::C);
    CHECK(ctx->vars.power_allowed);
}

TEST_CASE("AC Start draws its clamped current on PowerOn and carries its lock decision through CP C",
          "[evctl][start-handoff]") {
    using Cp = types::ev_board_support::EvCpState;
    const auto protocol = GENERATE(api::CarProtocol::ISO15118_2, api::CarProtocol::ISO15118_20);
    const bool lock_fails = GENERATE(false, true);
    TestFixture fx;
    fx.profile["protocols"] = {protocol == api::CarProtocol::ISO15118_2 ? "ISO15118_2" : "ISO15118_20"};
    fx.profile["behaviors"]["inlet_lock"] = lock_fails ? "lock_before_power" : "none";
    auto ctx = fx.make_ctx();
    std::vector<InletLock::Command> commands;
    ctx->inlet_lock =
        InletLock(std::chrono::seconds(lock_fails ? 0 : 10), [&](auto command) { commands.push_back(command); });
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);
    machine.feed(Event{BspMeasurementPayload{5, {}, {}}});
    machine.feed(Event{SlacStatePayload{"MATCHED"}});
    machine.feed(Event{IsoNegotiationEvt{api::Selected{protocol, api::CarService::AC, api::CarPayment::EIM}}});
    ctx->note_evse_ac_max_current(9);
    bool permitted = false;
    ctx->peer_actions.iso.permit_ac_start = [&] {
        permitted = true;
        CHECK(ctx->vars.applied_ac_current_a.value_or(0) == 0);
    };
    machine.feed(Event{IsoNegotiationEvt{IsoMilestone::PowerReady}});
    REQUIRE(permitted);
    REQUIRE(ctx->vars.commanded_cp == Cp::B);
    if (lock_fails) {
        REQUIRE(commands == std::vector<InletLock::Command>{InletLock::Command::Lock});
        const Event failed{InletLockUpdate{InletLockUpdate::Error::LockFailed}};
        EvCtlRuntime::apply_passthrough_vars(*ctx, failed);
        machine.feed(failed);
        machine.feed(Event{IsoNegotiationEvt{IsoMilestone::PowerDeliveryStartSent}});
        CHECK(machine.get_current_state_id() == StateId::Stopping);
        CHECK(ctx->vars.commanded_cp == Cp::B);
        CHECK_FALSE(ctx->vars.power_allowed);
        return;
    }
    ctx->set_behaviors({{{"inlet_lock", "lock_before_power"}}});
    ctx->note_evse_ac_max_current(8);
    fx.mocks.bsp.clear();
    machine.feed(Event{IsoNegotiationEvt{IsoMilestone::PowerDeliveryStartSent}});
    REQUIRE_FALSE(fx.mocks.bsp.records.empty());
    CHECK(fx.mocks.bsp.records.front() == "set_cp_state(cp_state=C)");
    machine.feed(pilot_input(types::board_support_common::Event::PowerOn));
    ctx->update_power_flow();
    CHECK(ctx->vars.applied_ac_current_a == 8);
    CHECK(commands.empty());
    CHECK(ctx->vars.commanded_cp == Cp::C);
}

TEST_CASE("DC release at zero volts distinguishes SDP failure from a lost wire session", "[evctl][dc-release]") {
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_2"};
    fx.profile["services"] = {"DC"};
    auto ctx = fx.make_ctx();
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);
    machine.feed(Event{BspMeasurementPayload{5, {}, {}}});
    machine.feed(Event{SlacStatePayload{"MATCHED"}});
    REQUIRE(ctx->vars.iso_session_active);
    const bool established = GENERATE(false, true);
    if (established) {
        const Event setup{IsoNegotiationEvt{IsoMilestone::SessionEstablished}};
        EvCtlRuntime::apply_passthrough_vars(*ctx, setup);
        machine.feed(setup);
    }
    const Event finished{IsoV2GFinishedEvt{}};
    EvCtlRuntime::apply_passthrough_vars(*ctx, finished);
    machine.feed(finished);
    REQUIRE(machine.get_current_state_id() == StateId::Done);
    const Event discharged{api::SetPresentValuesParams{0, {}}};
    EvCtlRuntime::apply_passthrough_vars(*ctx, discharged);
    machine.feed(discharged);
    CHECK(ctx->inlet_lock.removal_permitted() == !established);
}

TEST_CASE("Clearing an unlock failure waits for an explicit safe retry", "[evctl][unlock-retry]") {
    const bool mismatch = GENERATE(false, true);
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_2"};
    fx.profile["behaviors"]["slac_fallback_s"] = 0;
    auto ctx = fx.make_ctx();
    std::vector<InletLock::Command> commands;
    ctx->inlet_lock = InletLock({}, [&](auto command) { commands.push_back(command); });
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);
    const auto feed = [&](const Event& event) {
        EvCtlRuntime::apply_passthrough_vars(*ctx, event);
        machine.feed(event);
    };
    feed(mismatch ? Event{BspMeasurementPayload{5, {}, {}}} : Event{StopSessionCmd{}});
    REQUIRE(machine.get_current_state_id() == (mismatch ? StateId::NoCommonMode : StateId::Done));
    REQUIRE(commands.size() == 2);
    feed(Event{InletLockUpdate{InletLockUpdate::Error::UnlockFailed}});
    feed(Event{InletLockUpdate{InletLockUpdate::Error::UnlockCleared}});
    feed(Event{EvInfoPayload{}});
    CHECK(commands.size() == 2);
    feed(pilot_input(types::board_support_common::Event::PowerOn));
    feed(Event{StopSessionCmd{}});
    CHECK(commands.size() == 2);
    feed(pilot_input(types::board_support_common::Event::PowerOff));
    CHECK(commands.size() == 2);
    feed(Event{StopSessionCmd{}});
    CHECK(commands == std::vector<InletLock::Command>{InletLock::Command::Lock, InletLock::Command::Unlock,
                                                      InletLock::Command::Unlock});
}

TEST_CASE("Charger wake selects the preferred eligible protocol on the wake pilot", "[evctl][restart-offer]") {
    const bool running_at_deadline = GENERATE(false, true);
    const bool iec_first = GENERATE(false, true);
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_20", "IEC61851", "ISO15118_2"};
    fx.profile["services"] = {"DC", "AC"};
    if (iec_first) {
        fx.profile["protocols"] = {"IEC61851", "ISO15118_2"};
        fx.profile["services"] = {"AC"};
    }
    auto ctx = fx.make_ctx();
    std::vector<std::vector<std::string>> offers;
    ctx->peer_actions.iso.start_charging = [&](const CarProfile& car, car_api::ProtocolFault) {
        auto& namespaces = offers.emplace_back();
        for (const auto& protocol : iso15118::ev::session::build_sap_offer({IsoSession::preferences_for(car)}))
            namespaces.push_back(protocol.entry.protocol_namespace);
        return true;
    };
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);
    machine.feed(Event{BspMeasurementPayload{5, {}, {}}});
    machine.feed(Event{SlacStatePayload{"MATCHED"}});
    if (iec_first)
        REQUIRE(offers == std::vector<std::vector<std::string>>{{iso15118::ISO2_NAMESPACE}});
    else
        REQUIRE(offers == std::vector<std::vector<std::string>>{{iso15118::ISO20_DC_PROTOCOL_NAMESPACE,
                                                                 iso15118::ISO20_AC_PROTOCOL_NAMESPACE,
                                                                 iso15118::ISO2_NAMESPACE}});
    machine.feed(Event{
        IsoNegotiationEvt{api::Selected{api::CarProtocol::ISO15118_2, api::CarService::AC, api::CarPayment::EIM}}});
    REQUIRE(ctx->vars.selected());
    REQUIRE(ctx->vars.selected()->protocol == api::CarProtocol::ISO15118_2);
    machine.feed(Event{IsoStopFromChargerEvt{}});
    machine.feed(Event{IsoV2GFinishedEvt{}});
    REQUIRE(machine.get_current_state_id() == StateId::Plugged);
    drain(fx, machine);
    machine.feed(Event{BspMeasurementPayload{running_at_deadline ? 50.f : 100.f, {}, {}}});
    machine.feed(Event{StateDeadlineEvt{}});
    if (!running_at_deadline) {
        REQUIRE(machine.get_current_state_id() == StateId::Plugged);
        machine.feed(Event{BspMeasurementPayload{50, {}, {}}});
    }
    machine.feed(Event{SlacStatePayload{"MATCHED"}});
    if (iec_first) {
        REQUIRE(machine.get_current_state_id() == StateId::AcBasic);
        REQUIRE(ctx->vars.selected());
        CHECK(ctx->vars.selected()->protocol == api::CarProtocol::IEC61851);
        CHECK(ctx->vars.selected()->service == api::CarService::AC);
        CHECK(offers.size() == 1);
        machine.feed(Event{StateDeadlineEvt{}});
        CHECK(machine.get_current_state_id() == StateId::Charging);
        return;
    }
    REQUIRE(offers.size() == 2);
    CHECK(offers.back() == std::vector<std::string>{iso15118::ISO20_AC_PROTOCOL_NAMESPACE});
}

TEST_CASE("An exhausted AC-only offer releases the Combo inlet", "[evctl][ac-attempt-release]") {
    const bool matched = GENERATE(false, true);
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_2"};
    fx.profile["services"] = {"DC", "AC"};
    auto ctx = fx.make_ctx();
    std::vector<InletLock::Command> commands;
    ctx->inlet_lock = InletLock(std::chrono::seconds(2), [&](auto command) { commands.push_back(command); });
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);
    ctx->update_inlet_lock(InletLockUpdate{InletLock::Raw::Locked});
    machine.feed(Event{BspMeasurementPayload{50, {}, {}}});
    if (matched) {
        machine.feed(Event{SlacStatePayload{"MATCHED"}});
        machine.feed(Event{IsoNegotiationEvt{api::MismatchReason::NoCommonPayment}});
        machine.feed(Event{IsoV2GFinishedEvt{}});
    } else {
        machine.feed(Event{StateDeadlineEvt{}});
    }
    REQUIRE(machine.get_current_state_id() == StateId::NoCommonMode);
    REQUIRE(commands == std::vector<InletLock::Command>{InletLock::Command::Lock, InletLock::Command::Unlock});
    ctx->update_inlet_lock(InletLockUpdate{InletLock::Raw::Unlocked});
    CHECK(ctx->inlet_lock.removal_permitted());
}

TEST_CASE("Failed AC restart keeps DC release requirements for this plug", "[evctl][dc-restart-release]") {
    const bool acknowledged = GENERATE(false, true);
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_2"};
    fx.profile["services"] = {"DC", "AC"};
    auto ctx = fx.make_ctx();
    std::vector<InletLock::Command> commands;
    ctx->inlet_lock = InletLock({}, [&](auto command) { commands.push_back(command); });
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);
    const auto deliver = [&](Event event) {
        EvCtlRuntime::apply_passthrough_vars(*ctx, event);
        machine.feed(event);
    };
    finish_dc_for_charger_restart(machine, deliver, acknowledged);
    const bool high_voltage_at_restart = GENERATE(false, true);
    if (high_voltage_at_restart)
        deliver(Event{sample_inlet_voltage(400)});
    drain(fx, machine);
    deliver(Event{BspMeasurementPayload{50, {}, {}}});
    deliver(Event{StateDeadlineEvt{}});
    REQUIRE(machine.get_current_state_id() == StateId::SlacMatching);
    const bool failed_payment = GENERATE(false, true);
    if (failed_payment) {
        deliver(Event{SlacStatePayload{"MATCHED"}});
        deliver(tagged(IsoNegotiationEvt{IsoMilestone::SessionEstablished}, 2));
        deliver(Event{IsoNegotiationEvt{api::MismatchReason::NoCommonPayment}});
        if (GENERATE(false, true))
            deliver(tagged(IsoNegotiationEvt{IsoMilestone::SessionStopAcknowledged}, 2));
        deliver(Event{IsoV2GFinishedEvt{}});
        REQUIRE(machine.get_current_state_id() == StateId::NoCommonMode);
    } else {
        deliver(Event{StopSessionCmd{}});
        REQUIRE(machine.get_current_state_id() == StateId::Done);
    }
    CHECK(commands == std::vector<InletLock::Command>{InletLock::Command::Lock});
    deliver(Event{sample_inlet_voltage(400)});
    CHECK(commands == std::vector<InletLock::Command>{InletLock::Command::Lock});
    deliver(Event{sample_inlet_voltage(59)});
    if (acknowledged)
        CHECK(commands == std::vector<InletLock::Command>{InletLock::Command::Lock, InletLock::Command::Unlock});
    else
        CHECK(commands == std::vector<InletLock::Command>{InletLock::Command::Lock});
}

TEST_CASE("A pre-power DC fault retains the discharge gate through an AC-only restart", "[evctl][dc-prepower]") {
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_2"};
    fx.profile["services"] = {"DC", "AC"};
    auto ctx = fx.make_ctx();
    connect_inlet_lock(*ctx);
    auto machine = std::make_unique<fsm::v2::FSM<StateBase>>(std::make_unique<Plugged>(*ctx));
    drain(fx, *machine);
    everest::lib::util::thread_safe_queue<Event> queue;
    const auto deliver = [&](Event event) {
        queue.push(std::move(event));
        EvCtlRuntime::drain_step(machine, *ctx, queue, false);
    };
    deliver(Event{BspMeasurementPayload{5, {}, {}}});
    deliver(Event{SlacStatePayload{"MATCHED"}});
    deliver(tagged(IsoNegotiationEvt{IsoMilestone::SessionEstablished}, 1));
    deliver(tagged(
        IsoNegotiationEvt{api::Selected{api::CarProtocol::ISO15118_2, api::CarService::DC, api::CarPayment::EIM}}, 1));
    REQUIRE_FALSE(ctx->vars.power_allowed);
    const auto before_fault = sample_inlet_voltage(0);
    deliver(pilot_event(Pilot::E));
    REQUIRE(machine->get_current_state_id() == StateId::ChargerFault);
    SECTION("two DC attempts on the plug each need their own response") {
        deliver(Event{BspMeasurementPayload{5, {}, {}}});
        drain(fx, *machine);
        deliver(Event{BspMeasurementPayload{5, {}, {}}});
        deliver(Event{SlacStatePayload{"MATCHED"}});
        deliver(tagged(IsoNegotiationEvt{IsoMilestone::SessionEstablished}, 2));
        deliver(tagged(
            IsoNegotiationEvt{api::Selected{api::CarProtocol::ISO15118_2, api::CarService::DC, api::CarPayment::EIM}},
            2));
        deliver(Event{StopSessionCmd{}});
        deliver(Event{StateDeadlineEvt{}});
        REQUIRE(machine->get_current_state_id() == StateId::Done);
        deliver(Event{sample_inlet_voltage(0)});
        const bool older_first = GENERATE(false, true);
        fx.mocks.iso_admits = !older_first;
        deliver(tagged(IsoNegotiationEvt{IsoMilestone::SessionStopAcknowledged}, older_first ? 1 : 2));
        CHECK_FALSE(ctx->inlet_lock.removal_permitted());
        fx.mocks.iso_admits = older_first;
        deliver(tagged(IsoNegotiationEvt{IsoMilestone::SessionStopAcknowledged}, older_first ? 2 : 1));
        CHECK(ctx->inlet_lock.removal_permitted());
    }
    SECTION("nominal PWM starts an AC-only attempt") {
        deliver(Event{BspMeasurementPayload{50, {}, {}}});
        drain(fx, *machine);
        deliver(Event{BspMeasurementPayload{50, {}, {}}});
        REQUIRE(machine->get_current_state_id() == StateId::SlacMatching);
        REQUIRE(ctx->vars.session->hlc_offer->services == std::vector<api::CarService>{api::CarService::AC});
        SECTION("an AC session cannot acknowledge the earlier DC stop") {
            deliver(Event{SlacStatePayload{"MATCHED"}});
            deliver(tagged(IsoNegotiationEvt{IsoMilestone::SessionEstablished}, 2));
            deliver(tagged(IsoNegotiationEvt{api::Selected{api::CarProtocol::ISO15118_2, api::CarService::AC,
                                                           api::CarPayment::EIM}},
                           2));
            deliver(Event{StopSessionCmd{}});
            deliver(tagged(IsoNegotiationEvt{IsoMilestone::SessionStopAcknowledged}, 2));
            deliver(tagged(IsoV2GFinishedEvt{}, 2));
            REQUIRE(machine->get_current_state_id() == StateId::Done);
            deliver(Event{sample_inlet_voltage(0)});
            CHECK_FALSE(ctx->inlet_lock.removal_permitted());
        }
        SECTION("stopping during SLAC still needs both DC proofs") {
            deliver(Event{StopSessionCmd{}});
            REQUIRE(machine->get_current_state_id() == StateId::Done);
            CHECK_FALSE(ctx->inlet_lock.removal_permitted());
            deliver(Event{before_fault});
            const bool voltage_first = GENERATE(false, true);
            if (voltage_first)
                deliver(Event{sample_inlet_voltage(0)});
            else
                deliver(tagged(IsoNegotiationEvt{IsoMilestone::SessionStopAcknowledged}, 1));
            CHECK_FALSE(ctx->inlet_lock.removal_permitted());
            if (voltage_first)
                deliver(tagged(IsoNegotiationEvt{IsoMilestone::SessionStopAcknowledged}, 1));
            else
                deliver(Event{sample_inlet_voltage(0)});
            CHECK(ctx->inlet_lock.removal_permitted());
        }
    }
}

TEST_CASE("A late DC SessionStopRes releases the discharged inlet after cleanup", "[evctl][dc-late-stop]") {
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_2"};
    fx.profile["services"] = {"DC", "AC"};
    auto ctx = fx.make_ctx();
    connect_inlet_lock(*ctx);
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);
    const auto deliver = [&](Event event) {
        EvCtlRuntime::apply_passthrough_vars(*ctx, event);
        machine.feed(event);
    };
    deliver(Event{BspMeasurementPayload{5, {}, {}}});
    deliver(Event{SlacStatePayload{"MATCHED"}});
    deliver(tagged(IsoNegotiationEvt{IsoMilestone::SessionEstablished}, 7));
    deliver(tagged(
        IsoNegotiationEvt{api::Selected{api::CarProtocol::ISO15118_2, api::CarService::DC, api::CarPayment::EIM}}, 7));
    deliver(tagged(IsoNegotiationEvt{IsoMilestone::PowerReady}, 7));
    deliver(tagged(IsoDcPowerOnEvt{}, 7));
    deliver(pilot_event(Pilot::PowerOn));
    REQUIRE(machine.get_current_state_id() == StateId::Charging);
    deliver(Event{StopSessionCmd{}});
    deliver(tagged(IsoPowerDeliveryStoppedEvt{}, 7));
    REQUIRE(machine.get_current_state_id() == StateId::Stopping);
    const bool disabled = GENERATE(false, true);
    deliver(disabled ? Event{DisableCmd{}} : Event{StateDeadlineEvt{}});
    REQUIRE(machine.get_current_state_id() == (disabled ? StateId::Disabled : StateId::Done));
    REQUIRE_FALSE(ctx->vars.session);
    deliver(pilot_event(Pilot::PowerOff));
    const bool voltage_first = GENERATE(false, true);
    if (voltage_first)
        deliver(Event{sample_inlet_voltage(0)});
    CHECK_FALSE(ctx->inlet_lock.removal_permitted());
    deliver(tagged(IsoNegotiationEvt{IsoMilestone::SessionStopAcknowledged}, 7));
    if (!voltage_first) {
        CHECK_FALSE(ctx->inlet_lock.removal_permitted());
        deliver(Event{sample_inlet_voltage(0)});
    }
    CHECK(ctx->inlet_lock.removal_permitted());
}

TEST_CASE("EvController disable after a DC to AC restart preserves the AC release conditions",
          "[evctl][dc-ac-disable]") {
    TestFixture fx;
    fx.profile["protocols"] = {"ISO15118_2"};
    fx.profile["services"] = {"DC", "AC"};
    auto ctx = fx.make_ctx();
    std::vector<InletLock::Command> commands;
    ctx->inlet_lock = InletLock({}, [&](auto command) { commands.push_back(command); });
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    drain(fx, machine);
    const auto deliver = [&](Event event) {
        EvCtlRuntime::apply_passthrough_vars(*ctx, event);
        machine.feed(event);
    };
    finish_dc_for_charger_restart(machine, deliver, true);

    drain(fx, machine);
    deliver(Event{BspMeasurementPayload{50, {}, {}}});
    deliver(Event{StateDeadlineEvt{}});
    deliver(Event{SlacStatePayload{"MATCHED"}});
    deliver(tagged(IsoNegotiationEvt{IsoMilestone::SessionEstablished}, 2));
    deliver(tagged(
        IsoNegotiationEvt{api::Selected{api::CarProtocol::ISO15118_2, api::CarService::AC, api::CarPayment::EIM}}, 2));
    deliver(tagged(IsoNegotiationEvt{IsoMilestone::PowerReady}, 2));
    deliver(tagged(IsoNegotiationEvt{IsoMilestone::PowerDeliveryStartSent}, 2));
    REQUIRE(machine.get_current_state_id() == StateId::Charging);
    REQUIRE(ctx->vars.power_allowed);
    deliver(Event{StopSessionCmd{}});
    deliver(tagged(IsoPowerDeliveryStoppedEvt{}, 2));
    deliver(tagged(IsoNegotiationEvt{IsoMilestone::SessionStopAcknowledged}, 2));
    deliver(tagged(IsoV2GFinishedEvt{}, 2));
    REQUIRE(machine.get_current_state_id() == StateId::Done);
    deliver(Event{sample_inlet_voltage(0)});
    REQUIRE(ctx->vars.awaiting_ac_power_off);
    REQUIRE(commands == std::vector<InletLock::Command>{InletLock::Command::Lock});

    deliver(Event{DisableCmd{}});
    REQUIRE(machine.get_current_state_id() == StateId::Disabled);
    REQUIRE(ctx->vars.commanded_cp == types::ev_board_support::EvCpState::A);
    CHECK(commands == std::vector<InletLock::Command>{InletLock::Command::Lock});
    deliver(Event{sample_inlet_voltage(0)});
    CHECK(commands == std::vector<InletLock::Command>{InletLock::Command::Lock});
}

TEST_CASE("EvController keeps an established DIN stop outstanding after a failed SDP retry", "[evctl][din-stop]") {
    TestFixture fx;
    fx.profile["protocols"] = {"DIN70121", "ISO15118_2"};
    fx.profile["services"] = {"DC", "AC"};
    auto ctx = fx.make_ctx();
    connect_inlet_lock(*ctx);
    auto machine = std::make_unique<fsm::v2::FSM<StateBase>>(std::make_unique<Plugged>(*ctx));
    drain(fx, *machine);
    everest::lib::util::thread_safe_queue<Event> queue;
    const auto deliver = [&](Event event) {
        queue.push(std::move(event));
        EvCtlRuntime::drain_step(machine, *ctx, queue, false);
    };
    deliver(Event{BspMeasurementPayload{5, {}, {}}});
    deliver(Event{SlacStatePayload{"MATCHED"}});
    REQUIRE(ctx->vars.session);
    REQUIRE(ctx->vars.session->hlc_offer);
    REQUIRE(ctx->vars.session->hlc_offer->services ==
            std::vector<api::CarService>{api::CarService::DC, api::CarService::AC});
    deliver(tagged(IsoNegotiationEvt{api::Substate::Discovery2}, 1));
    deliver(tagged(IsoNegotiationEvt{IsoMilestone::DcSessionEstablished}, 1));
    REQUIRE_FALSE(ctx->vars.selected());
    deliver(pilot_event(Pilot::E));
    REQUIRE(machine->get_current_state_id() == StateId::ChargerFault);
    deliver(tagged(IsoV2GFinishedEvt{}, 1));

    deliver(pilot_event(Pilot::A));
    drain(fx, *machine);
    deliver(Event{BspMeasurementPayload{5, {}, {}}});
    deliver(Event{SlacStatePayload{"MATCHED"}});
    REQUIRE(machine->get_current_state_id() == StateId::V2GNegotiating);
    deliver(tagged(IsoV2GFinishedEvt{}, 2));
    REQUIRE(machine->get_current_state_id() == StateId::Done);
    deliver(Event{sample_inlet_voltage(0)});
    CHECK_FALSE(ctx->inlet_lock.removal_permitted());
    fx.mocks.iso_admits = false;
    deliver(tagged(IsoNegotiationEvt{IsoMilestone::SessionStopAcknowledged}, 2));
    CHECK_FALSE(ctx->inlet_lock.removal_permitted());
    deliver(tagged(IsoNegotiationEvt{IsoMilestone::SessionStopAcknowledged}, 1));
    CHECK(ctx->inlet_lock.removal_permitted());
}
