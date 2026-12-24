// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "../main/EvCtlRuntime.hpp"
#include "../main/EventDispatch.hpp"
#include "../main/Events.hpp"
#include "../main/FsmContext.hpp"
#include "../main/PeerSubscriptions.hpp"
#include "../main/states/Charging.hpp"
#include "../main/states/ChargingPwmPaused.hpp"
#include "../main/states/Done.hpp"
#include "../main/states/Paused.hpp"
#include "../main/states/Plugged.hpp"
#include "../main/states/Stopping.hpp"
#include "../main/states/Unplugged.hpp"
#include "../main/states/V2GNegotiating.hpp"
#include "TestFixture.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <everest/util/fsm/fsm.hpp>
#include <everest/util/queue/thread_safe_queue.hpp>
#include <everest_api_types/ev_controller/codec.hpp>

#include <algorithm>
#include <chrono>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace module;
using namespace module::test;
namespace api = everest::lib::API::V1_0::types::ev_controller;

namespace {

int count_kind(const TimerSink& timer, EventKind kind) {
    int count = 0;
    for (const auto& ev : timer.enqueued_events) {
        count += kind_of(ev) == kind ? 1 : 0;
    }
    return count;
}

int begin_session_count(const TimerSink& timer) {
    return count_kind(timer, EventKind::BeginSession);
}

const std::string cp_a = "set_cp_state(cp_state=A)";
const std::string cp_b = "set_cp_state(cp_state=B)";

using Machine = fsm::v2::FSM<StateBase>;

// Feeds what was queued, oldest first, as EvCtlRuntime::on_wake drains its queue, with a
// patch_car going to the pre-FSM interceptor as it does there.
void drain(TimerSink& timer, FsmContext& ctx, Machine& machine) {
    while (!timer.enqueued_events.empty()) {
        Event ev = std::move(timer.enqueued_events.front());
        timer.enqueued_events.erase(timer.enqueued_events.begin());
        if (const auto* spec = std::get_if<api::CarProfilePatch>(&ev.payload)) {
            ctx.patch_car(*spec);
        } else {
            machine.feed(ev);
        }
    }
}

Event pwm_measurement() {
    return Event{BspMeasurementPayload{50.0f, std::nullopt, ::types::board_support_common::ProximityPilot{}}};
}

StateId finish_stop(StateBase::Result into_stopping) {
    REQUIRE(into_stopping.new_state);
    REQUIRE(into_stopping.new_state->get_id() == StateId::Stopping);
    auto result = into_stopping.new_state->feed(Event{EventKind::IsoV2GFinished});
    REQUIRE(result.new_state);
    return result.new_state->get_id();
}

} // namespace

TEST_CASE("an EV stays plugged when its session ends", "[evctl][session-end]") {
    TestFixture fx;

    SECTION("a stop from the charger ends in Plugged with the session cleared") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        Charging charging{*ctx};

        CHECK(finish_stop(charging.feed(Event{EventKind::IsoStopFromCharger})) == StateId::Plugged);
        CHECK_FALSE(ctx->vars.session.has_value());
    }

    SECTION("Done does not begin a new session") {
        auto ctx = fx.make_ctx();
        Stopping stopping{*ctx};
        auto result = stopping.feed(Event{EventKind::IsoV2GFinished});
        REQUIRE(result.new_state);

        result.new_state->enter();

        CHECK(begin_session_count(fx.timer) == 0);
        CHECK(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=B)"));
    }

    SECTION("an AC IEC stop clears the session and enters Done") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        Charging charging{*ctx};

        auto result = charging.feed(Event{EventKind::StopSession});

        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Done);
        CHECK_FALSE(ctx->vars.session.has_value());
    }

    SECTION("an AC IEC stop during a PWM pause clears the session and enters Done") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        ChargingPwmPaused paused{*ctx};

        auto result = paused.feed(Event{EventKind::StopSession});

        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Done);
        CHECK_FALSE(ctx->vars.session.has_value());
    }

    SECTION("a fresh plug still begins a session") {
        auto ctx = fx.make_ctx();
        Plugged plugged{*ctx};

        plugged.enter();

        CHECK(begin_session_count(fx.timer) == 1);
    }
}

TEST_CASE("a BeginSession queued by an earlier plug begins nothing", "[evctl][session-end][begin-session]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    const auto queue_replug = [&] {
        ctx->enqueue(pilot_input(::types::board_support_common::Event::A));
        ctx->enqueue(pilot_input(::types::board_support_common::Event::Disconnected));
        ctx->enqueue(pilot_input(::types::board_support_common::Event::A));
    };

    SECTION("two plugs' BeginSessions begin one session") {
        Machine machine{std::make_unique<Unplugged>(*ctx)};
        fx.mocks.bsp.clear();
        queue_replug();

        drain(fx.timer, *ctx, machine);

        CHECK(std::count_if(fx.mocks.bsp.records.begin(), fx.mocks.bsp.records.end(),
                            [](const std::string& r) { return r.find("set_three_phases") != std::string::npos; }) == 1);
        CHECK(ctx->vars.session.has_value());
    }

    SECTION("a stop sent while the second plug is entered holds the EV") {
        // The charger's PWM and an operator's stop, arriving while the second plug sets CP B.
        int cp_b_count = 0;
        ctx->peer_actions.bsp.set_cp = [&](::types::ev_board_support::EvCpState state) {
            fx.mocks.bsp.call_set_cp_state(state);
            if (state == ::types::ev_board_support::EvCpState::B && ++cp_b_count == 2) {
                ctx->enqueue(pwm_measurement());
                ctx->enqueue(Event{StopSessionCmd{}});
            }
        };
        Machine machine{std::make_unique<Unplugged>(*ctx)};
        queue_replug();

        drain(fx.timer, *ctx, machine);
        machine.feed(pwm_measurement());
        machine.feed(pwm_measurement());

        CHECK(machine.get_current_state_id() == StateId::Done);
        CHECK_FALSE(ctx->vars.session.has_value());
        const auto last_cp = std::find_if(fx.mocks.bsp.records.rbegin(), fx.mocks.bsp.records.rend(),
                                          [](const std::string& r) { return r.rfind("set_cp_state", 0) == 0; });
        REQUIRE(last_cp != fx.mocks.bsp.records.rend());
        CHECK(*last_cp == cp_b);
    }
}

TEST_CASE("a held session needs a deliberate pilot cycle", "[evctl][session-end][replug]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->pilot_present = true;
    Machine machine{std::make_unique<Done>(*ctx, true)};
    REQUIRE(begin_session_count(fx.timer) == 0);
    machine.feed(pilot_input(::types::board_support_common::Event::A));
    machine.feed(pwm_measurement());
    CHECK(machine.get_current_state_id() == StateId::Done);
    CHECK_FALSE(ctx->vars.session);
    CHECK(begin_session_count(fx.timer) == 0);
    fx.mocks.bsp.clear();
    machine.feed(pilot_input(::types::board_support_common::Event::Disconnected));
    CHECK(machine.get_current_state_id() == StateId::Unplugged);
    CHECK(fx.timer.state_timer_arms.empty());
    machine.feed(Event{StateDeadlineEvt{}});
    CHECK(machine.get_current_state_id() == StateId::Unplugged);
    machine.feed(pilot_input(::types::board_support_common::Event::A));
    drain(fx.timer, *ctx, machine);
    CHECK(machine.get_current_state_id() == StateId::Plugged);
    CHECK(ctx->vars.session);
    CHECK(index_of_substr(fx.mocks.bsp.records, cp_a) < index_of_substr(fx.mocks.bsp.records, cp_b));
}

TEST_CASE("the forced end of a stop stops the V2G session again", "[evctl][session-end]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::DcIso2);
    Stopping stopping{*ctx};
    stopping.enter();
    const auto count_stops = [&] {
        return std::count(fx.mocks.iso.records.begin(), fx.mocks.iso.records.end(), std::string{"stop_charging()"});
    };
    const auto stops_on_enter = count_stops();

    SECTION("on the deadline") {
        auto result = stopping.feed(Event{EventKind::StateDeadline});

        REQUIRE(result.new_state);
        CHECK(result.new_state->get_id() == StateId::Done);
        CHECK(count_stops() == stops_on_enter + 1);
    }

    SECTION("not when the session reported finished") {
        auto result = stopping.feed(Event{EventKind::IsoV2GFinished});

        REQUIRE(result.new_state);
        CHECK(count_stops() == stops_on_enter);
    }
}

TEST_CASE("a pilot disconnect during an ISO session ends unplugged", "[evctl][session-end]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::DcIso2);
    StateBase::ContainerType state;
    SECTION("from Charging") {
        state = std::make_unique<Charging>(*ctx);
    }
    SECTION("from Paused") {
        state = std::make_unique<Paused>(*ctx);
    }
    SECTION("from V2GNegotiating") {
        state = std::make_unique<V2GNegotiating>(*ctx);
    }
    SECTION("from Stopping") {
        state = std::make_unique<Stopping>(*ctx);
    }
    Machine machine{std::move(state)};
    machine.feed(pilot_input(::types::board_support_common::Event::Disconnected));
    CHECK(machine.get_current_state_id() == StateId::Unplugged);
    CHECK_FALSE(ctx->vars.session);
    machine.feed(Event{IsoV2GFinishedEvt{}});
    machine.feed(Event{StateDeadlineEvt{}});
    CHECK(machine.get_current_state_id() == StateId::Unplugged);
}

TEST_CASE("a pilot disconnect aborts the V2G session without a SessionStop", "[evctl][session-end]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::DcIso2);
    StateBase::ContainerType state;
    SECTION("from Charging") {
        state = std::make_unique<Charging>(*ctx);
    }
    SECTION("from V2GNegotiating") {
        state = std::make_unique<V2GNegotiating>(*ctx);
    }
    Machine machine{std::move(state)};
    fx.mocks.iso.clear();
    machine.feed(pilot_input(::types::board_support_common::Event::Disconnected));
    REQUIRE(machine.get_current_state_id() == StateId::Unplugged);
    CHECK(contains_substr(fx.mocks.iso.records, "abort_charging()"));
    CHECK_FALSE(contains_substr(fx.mocks.iso.records, "stop_charging()"));
}

TEST_CASE("a V2G session that ends during negotiation ends the stop", "[evctl][session-end]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->pilot_present = true;
    set_mode(*ctx, api::ChargeMode::DcIso2);
    Machine machine{std::make_unique<V2GNegotiating>(*ctx)};
    SECTION("before power ready") {
    }
    SECTION("after a DC power ready closed the contactor") {
        machine.feed(Event{IsoNegotiationEvt{IsoMilestone::PowerReady}});
        REQUIRE(machine.get_current_state_id() == StateId::V2GNegotiating);
        REQUIRE(contains_substr(fx.mocks.bsp.records, "set_cp_state(cp_state=C)"));
    }
    fx.mocks.bsp.clear();
    machine.feed(Event{IsoV2GFinishedEvt{}});
    CHECK(machine.get_current_state_id() == StateId::Done);
    CHECK_FALSE(ctx->vars.session);
    REQUIRE_FALSE(fx.mocks.bsp.records.empty());
    CHECK(index_of_substr(fx.mocks.bsp.records, "allow_power_on(value=false)") >= 0);
    const auto last_cp = std::find_if(fx.mocks.bsp.records.rbegin(), fx.mocks.bsp.records.rend(),
                                      [](const std::string& r) { return r.rfind("set_cp_state", 0) == 0; });
    REQUIRE(last_cp != fx.mocks.bsp.records.rend());
    CHECK(*last_cp == cp_b);
    CHECK(begin_session_count(fx.timer) == 0);
    const auto fault_topic = fx.topics.everest_to_extern("fault");
    REQUIRE(topic_recorded(fx.sink, fault_topic));
    const auto fault = api::deserialize<api::FaultReport>(payload_for(fx.sink, fault_topic));
    CHECK(fault.type == api::FaultType::V2GTimeout);
    CHECK(fault.message == std::optional<std::string>{"V2G session ended during negotiation"});
}

TEST_CASE("a V2G session end before the resumed start is sent belongs to the paused session", "[evctl][session-end]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::DcIso2);
    ctx->vars.resume_awaiting_pwm = true;
    Machine machine{std::make_unique<V2GNegotiating>(*ctx)};
    machine.feed(Event{IsoV2GFinishedEvt{}});
    CHECK(machine.get_current_state_id() == StateId::V2GNegotiating);
    CHECK(ctx->vars.session);
}

TEST_CASE("a stop holds CP C while the V2G session winds down", "[evctl][session-end][stop-hold]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->vars.iso_session_active = true;
    const auto released = [&] {
        return contains_substr(fx.mocks.bsp.records, cp_b) &&
               contains_substr(fx.mocks.bsp.records, "allow_power_on(value=false)");
    };

    SECTION("until PowerDelivery(Stop) is accepted") {
        set_mode(*ctx, api::ChargeMode::DcIso2);
        Machine machine{std::make_unique<Stopping>(*ctx)};
        CHECK(contains_substr(fx.mocks.iso.records, "stop_charging()"));
        CHECK_FALSE(contains_substr(fx.mocks.bsp.records, cp_b));
        CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=false)"));

        machine.feed(Event{IsoPowerDeliveryStoppedEvt{}});
        CHECK(machine.get_current_state_id() == StateId::Stopping);
        CHECK(index_of_substr(fx.mocks.bsp.records, "allow_power_on(value=false)") <
              index_of_substr(fx.mocks.bsp.records, cp_b));
        CHECK(released());

        machine.feed(Event{IsoV2GFinishedEvt{}});
        CHECK(machine.get_current_state_id() == StateId::Done);
    }

    // [V2G2-848] [V2G20-848]: B goes in the step that handles the AC Stop write.
    SECTION("until an AC PowerDelivery(Stop) is written") {
        set_mode(*ctx, api::ChargeMode::AcIsoD20);
        Machine machine{std::make_unique<Stopping>(*ctx)};
        CHECK_FALSE(released());
        machine.feed(Event{IsoPowerDeliveryStoppedEvt{}});
        CHECK(released());
    }

    SECTION("until the session ends when it ends without PowerDelivery(Stop)") {
        set_mode(*ctx, api::ChargeMode::AcIsoD20);
        Machine machine{std::make_unique<Stopping>(*ctx)};
        CHECK_FALSE(released());
        ctx->vars.iso_session_active = false;
        machine.feed(Event{IsoV2GFinishedEvt{}});
        CHECK(machine.get_current_state_id() == StateId::Done);
        CHECK(released());
    }

    SECTION("for MCS until the session ends") {
        set_mode(*ctx, api::ChargeMode::DcIsoD20);
        ctx->pending_car.inlet = api::CarInlet::MCS;
        ctx->pending_car.services = {api::CarService::MCS};
        ensure_session(*ctx).selected =
            api::Selected{api::CarProtocol::ISO15118_20, api::CarService::MCS, api::CarPayment::EIM};
        Machine machine{std::make_unique<Stopping>(*ctx)};
        machine.feed(Event{IsoPowerDeliveryStoppedEvt{}});
        CHECK_FALSE(released());
        ctx->vars.iso_session_active = false;
        machine.feed(Event{IsoV2GFinishedEvt{}});
        CHECK(machine.get_current_state_id() == StateId::Done);
        CHECK(released());
    }

    SECTION("until the deadline") {
        set_mode(*ctx, api::ChargeMode::DcIsoD20);
        ctx->pending_car.inlet = api::CarInlet::MCS;
        ctx->pending_car.services = {api::CarService::MCS};
        ensure_session(*ctx).selected =
            api::Selected{api::CarProtocol::ISO15118_20, api::CarService::MCS, api::CarPayment::EIM};
        Machine machine{std::make_unique<Stopping>(*ctx)};
        machine.feed(Event{StateDeadlineEvt{}});
        CHECK(machine.get_current_state_id() == StateId::Done);
        CHECK(released());
    }

    SECTION("not when the stop aborts the session") {
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ctx->vars.abort_on_stop = true;
        Machine machine{std::make_unique<Stopping>(*ctx)};
        CHECK(contains_substr(fx.mocks.iso.records, "abort_charging()"));
        CHECK(released());
    }

    SECTION("not without a live session") {
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ctx->vars.iso_session_active = false;
        Machine machine{std::make_unique<Stopping>(*ctx)};
        CHECK(released());
    }

    SECTION("not into a software fault") {
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ctx->set_cp(::types::ev_board_support::EvCpState::C);
        Machine machine{std::make_unique<Stopping>(*ctx)};
        machine.feed(Event{InternalFault{api::FaultType::Internal, std::string{"boom"}}});
        CHECK(machine.get_current_state_id() == StateId::Faulted);
        CHECK(released());
    }
}

TEST_CASE("a fault releases CP C", "[evctl][session-end][fault]") {
    TestFixture fx;
    const auto last_cp = [&] {
        const auto it = std::find_if(fx.mocks.bsp.records.rbegin(), fx.mocks.bsp.records.rend(),
                                     [](const std::string& r) { return r.rfind("set_cp_state", 0) == 0; });
        return it == fx.mocks.bsp.records.rend() ? std::string{} : *it;
    };

    SECTION("after a DC power ready") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        Machine machine{std::make_unique<V2GNegotiating>(*ctx)};
        machine.feed(Event{IsoNegotiationEvt{IsoMilestone::PowerReady}});
        REQUIRE(last_cp() == "set_cp_state(cp_state=C)");
        machine.feed(Event{InternalFault{api::FaultType::Internal, std::string{"boom"}}});
        CHECK(machine.get_current_state_id() == StateId::Faulted);
        CHECK(last_cp() == cp_b);
    }

    SECTION("from a pause that holds C") {
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::DcIso2);
        ctx->vars.iso_session_active = true;
        ctx->set_cp(::types::ev_board_support::EvCpState::C);
        Machine machine{std::make_unique<Paused>(*ctx)};
        REQUIRE(last_cp() == "set_cp_state(cp_state=C)");
        machine.feed(Event{InternalFault{api::FaultType::Internal, std::string{"boom"}}});
        CHECK(machine.get_current_state_id() == StateId::Faulted);
        CHECK(last_cp() == cp_b);
    }

    SECTION("when a handler throws while C is held") {
        PeerActions actions = make_peer_actions(fx.mocks);
        bool thrown = false;
        actions.iso.stop_charging = [&] {
            fx.mocks.iso.call_stop_charging();
            if (!std::exchange(thrown, true)) {
                throw std::runtime_error("simulated peer action failure");
            }
        };
        FsmContext ctx{std::move(actions),
                       [&fx](const std::string& topic, const std::string& payload) { fx.sink(topic, payload); },
                       [&fx](std::chrono::milliseconds ms) { fx.timer.arm(ms); },
                       [&fx]() { fx.timer.cancel(); },
                       [&fx](int ms) { fx.timer.arm_tick(ms); },
                       [&fx]() { fx.timer.disarm_tick(); },
                       [&fx](Event ev) { fx.timer.record_enqueue(std::move(ev)); },
                       [&fx](std::chrono::milliseconds ms) { fx.timer.arm_curve(ms); },
                       fx.cfg,
                       fx.topics};
        set_mode(ctx, api::ChargeMode::DcIso2);
        ctx.vars.iso_session_active = true;
        auto fsm = std::make_unique<Machine>(std::make_unique<Charging>(ctx));
        REQUIRE(last_cp() == "set_cp_state(cp_state=C)");
        feed_with_fault_isolation(fsm, ctx, Event{EventKind::StopSession});
        REQUIRE(thrown);
        CHECK(fsm->get_current_state_id() == StateId::Faulted);
        CHECK(last_cp() == cp_b);
    }
}

TEST_CASE("a pause releases CP C when PowerDelivery(Stop) is accepted", "[evctl][session-end][stop-hold]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::DcIso2);
    ctx->vars.iso_session_active = true;
    Machine machine{std::make_unique<Paused>(*ctx)};
    CHECK_FALSE(contains_substr(fx.mocks.bsp.records, cp_b));
    machine.feed(Event{IsoPowerDeliveryStoppedEvt{}});
    CHECK(machine.get_current_state_id() == StateId::Paused);
    CHECK(contains_substr(fx.mocks.bsp.records, cp_b));
}

// [V2G20-848] [V2G20-849]: CP stays C until PowerDeliveryReq(Stop) is sent.
TEST_CASE("an ISO 15118-20 AC pause releases CP C once PowerDelivery(Stop) is written",
          "[evctl][session-end][stop-hold]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::AcIsoD20);
    ctx->vars.iso_session_active = true;
    Machine machine{std::make_unique<Paused>(*ctx)};
    CHECK_FALSE(contains_substr(fx.mocks.bsp.records, cp_b));
    machine.feed(Event{IsoPowerDeliveryStoppedEvt{}});
    CHECK(machine.get_current_state_id() == StateId::Paused);
    CHECK(index_of_substr(fx.mocks.bsp.records, "allow_power_on(value=false)") <
          index_of_substr(fx.mocks.bsp.records, cp_b));
}

TEST_CASE("an ISO 15118-20 AC pause without a live session releases CP C at once", "[evctl][session-end][stop-hold]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::AcIsoD20);
    Machine machine{std::make_unique<Paused>(*ctx)};
    CHECK(contains_substr(fx.mocks.bsp.records, cp_b));
}

TEST_CASE("A stopped basic car releases the inlet and waits in Done", "[evctl][done]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ensure_session(*ctx).selected = api::Selected{api::CarProtocol::IEC61851, api::CarService::AC, {}};
    ctx->pilot_present = true;
    ctx->activate_car();
    Machine machine{std::make_unique<Charging>(*ctx)};
    machine.feed(Event{StopSessionCmd{}});
    machine.feed(pwm_measurement());
    machine.feed(Event{QueryStateCmd{}});
    const auto state =
        api::deserialize<api::StateReport>(last_payload_for(fx.sink, fx.topics.everest_to_extern("state")));
    CHECK(state.state == api::State::Done);
    CHECK(ctx->pilot_present);
    CHECK_FALSE(ctx->inlet_lock.removal_permitted());
    machine.feed(pilot_input(types::board_support_common::Event::PowerOff));
    CHECK(ctx->inlet_lock.removal_permitted());
}

TEST_CASE("A trusted inlet lock failure during transfer ends the live session", "[evctl][inlet-stop]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->inlet_lock = InletLock({}, [](InletLock::Command) {});
    ctx->inlet_lock.decide(InletLock::Hook::Plug, InletLock::Policy::LockOnPlug);
    REQUIRE(ctx->inlet_lock.power_permitted());
    ensure_session(*ctx).selected =
        api::Selected{api::CarProtocol::ISO15118_2, api::CarService::DC, api::CarPayment::EIM};
    ctx->vars.iso_session_active = true;
    std::string wire_code;
    ctx->peer_actions.iso.set_connector_lock_fault = [&](auto code, auto) { wire_code = code; };
    Machine machine{std::make_unique<Charging>(*ctx)};
    const InletLockUpdate failure{InletLockUpdate::Error::LockFailed};
    ctx->update_inlet_lock(failure);
    machine.feed(Event{failure});
    ctx->publish_inlet_lock();
    CHECK(machine.get_current_state_id() == StateId::Stopping);
    CHECK_FALSE(ctx->inlet_lock.power_permitted());
    CHECK(wire_code == "FAILED_ChargerConnectorLockFault");
}

TEST_CASE("A lock fault held for CableCheck keeps Stopping until the session ends", "[evctl][inlet-stop]") {
    const auto protocol = GENERATE(api::CarProtocol::DIN70121, api::CarProtocol::ISO15118_2);
    const auto report = GENERATE(std::string{"cable_check"}, std::string{"session_stop"});
    CAPTURE(protocol, report);
    TestFixture fx;
    fx.profile["behaviors"]["lock_fault_report"] = report;
    auto ctx = fx.make_ctx();
    ctx->inlet_lock = InletLock({}, [](InletLock::Command) {});
    ctx->inlet_lock.decide(InletLock::Hook::Plug, InletLock::Policy::LockOnPlug);
    ensure_session(*ctx).selected = api::Selected{protocol, api::CarService::DC, api::CarPayment::EIM};
    ctx->vars.iso_session_active = true;
    ctx->update_inlet_lock(InletLockUpdate{InletLockUpdate::Error::LockFailed});
    fx.timer.clear();
    Machine machine{std::make_unique<Stopping>(*ctx)};
    REQUIRE_FALSE(fx.timer.state_timer_arms.empty());
    if (report == "cable_check") {
        CHECK(fx.timer.state_timer_arms.back() == std::chrono::seconds(66));
    } else {
        CHECK(fx.timer.state_timer_arms.back() == std::chrono::seconds(10));
    }
    machine.feed(Event{IsoV2GFinishedEvt{}});
    CHECK(machine.get_current_state_id() == StateId::Done);
    machine.feed(Event{IsoV2GFinishedEvt{}});
    CHECK(machine.get_current_state_id() == StateId::Done);
}

TEST_CASE("An unplugged internal fault recovers through Disable", "[evctl][fault-exit]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    Machine machine{std::make_unique<Unplugged>(*ctx)};
    machine.feed(Event{InternalFault{}});
    REQUIRE(machine.get_current_state_id() == StateId::Faulted);
    machine.feed(Event{DisableCmd{}});
    CHECK(machine.get_current_state_id() == StateId::Disabled);
}

TEST_CASE("DC inlet release requires a session end and a fresh safe inlet voltage", "[evctl][dc-release]") {
    enum class End {
        Acknowledged,
        CommunicationLost,
        Live
    };
    for (const auto end : {End::Acknowledged, End::CommunicationLost, End::Live}) {
        TestFixture fx;
        auto ctx = fx.make_ctx();
        ensure_session(*ctx).selected =
            api::Selected{api::CarProtocol::ISO15118_2, api::CarService::DC, api::CarPayment::EIM};
        configure_mode(ctx->pending_car, api::ChargeMode::DcIso2);
        REQUIRE(ctx->iso_start_charging());
        Machine machine{std::make_unique<Charging>(*ctx)};
        const auto deliver = [&](Event event) {
            EvCtlRuntime::apply_passthrough_vars(*ctx, event);
            machine.feed(event);
        };
        deliver(Event{IsoNegotiationEvt{IsoMilestone::SessionEstablished}});
        deliver(Event{sample_inlet_voltage(0)});
        const auto delayed_sample = sample_inlet_voltage(0);
        const Event queued_low{delayed_sample};
        deliver(Event{StopSessionCmd{}});
        if (end == End::Acknowledged)
            deliver(Event{IsoNegotiationEvt{IsoMilestone::SessionStopAcknowledged}});
        if (end != End::Live)
            deliver(Event{IsoV2GFinishedEvt{}});
        REQUIRE(machine.get_current_state_id() == (end == End::Live ? StateId::Stopping : StateId::Done));
        CHECK_FALSE(ctx->inlet_lock.removal_permitted());
        deliver(Event{delayed_sample});
        CHECK_FALSE(ctx->inlet_lock.removal_permitted());
        deliver(queued_low);
        CHECK_FALSE(ctx->inlet_lock.removal_permitted());
        EvInfoPayload battery{};
        battery.ev_info.present_voltage = 5;
        deliver(Event{battery});
        CHECK_FALSE(ctx->inlet_lock.removal_permitted());
        battery.ev_info.present_voltage = 400;
        deliver(Event{battery});
        deliver(Event{DcEvsePresentVoltagePayload{0}});
        CHECK_FALSE(ctx->inlet_lock.removal_permitted());
        deliver(Event{sample_inlet_voltage(60)});
        CHECK_FALSE(ctx->inlet_lock.removal_permitted());
        deliver(Event{sample_inlet_voltage(59.9)});
        CHECK(ctx->inlet_lock.removal_permitted() == (end != End::Live));
    }
}

TEST_CASE("The inlet waits for AC current and board power to stop", "[evctl][ac-release]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ensure_session(*ctx).selected = api::Selected{api::CarProtocol::IEC61851, api::CarService::AC, {}};
    Machine machine{std::make_unique<Charging>(*ctx)};
    const auto deliver = [&](Event event) {
        EvCtlRuntime::apply_passthrough_vars(*ctx, event);
        machine.feed(event);
    };
    const auto queued_off = pilot_input(types::board_support_common::Event::PowerOff);
    deliver(Event{StopSessionCmd{}});
    CHECK_FALSE(ctx->inlet_lock.removal_permitted());
    deliver(queued_off);
    CHECK_FALSE(ctx->inlet_lock.removal_permitted());
    EvInfoPayload battery{};
    battery.ev_info.present_current = 0;
    deliver(Event{battery});
    CHECK_FALSE(ctx->inlet_lock.removal_permitted());
    deliver(pilot_input(types::board_support_common::Event::PowerOff));
    CHECK(ctx->inlet_lock.removal_permitted());
}

TEST_CASE("An initially ready pilot needs fresh contactor feedback before AC release", "[evctl][ac-release]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    Machine machine{std::make_unique<Unplugged>(*ctx)};
    machine.feed(pilot_input(types::board_support_common::Event::C));
    machine.feed(Event{StopSessionCmd{}});
    REQUIRE(machine.get_current_state_id() == StateId::Done);
    CHECK_FALSE(ctx->inlet_lock.removal_permitted());
    machine.feed(pilot_input(types::board_support_common::Event::PowerOff));
    CHECK(ctx->inlet_lock.removal_permitted());
}

TEST_CASE("Waiting for the inlet reports the selected ISO session", "[evctl][before-power]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->inlet_lock = InletLock(std::chrono::seconds(10), [](auto) {});
    ensure_session(*ctx).selected =
        api::Selected{api::CarProtocol::ISO15118_20, api::CarService::AC, api::CarPayment::EIM};
    ctx->vars.iso_session_active = true;
    Machine machine{std::make_unique<Charging>(*ctx)};
    const auto topic = fx.topics.everest_to_extern("state");
    auto state = api::deserialize<api::StateReport>(last_payload_for(fx.sink, topic));
    CHECK(state.state == api::State::V2GNegotiating);
    CHECK(state.substate == api::Substate::Selected);
    CHECK_FALSE(ctx->vars.power_allowed);
    machine.feed(Event{QueryStateCmd{}});
    state = api::deserialize<api::StateReport>(last_payload_for(fx.sink, topic));
    CHECK(state.substate == api::Substate::Selected);
    const InletLockUpdate locked{InletLock::Raw::Locked};
    ctx->update_inlet_lock(locked);
    machine.feed(Event{locked});
    CHECK(ctx->vars.power_allowed);
    CHECK(ctx->vars.commanded_cp == types::ev_board_support::EvCpState::C);
}

TEST_CASE("Only a DC inlet reading becomes a release input", "[evctl][inlet-clock]") {
    using types::ev_board_support::InletCircuit;
    const std::string acquired = "2026-01-02T03:04:05.123Z";
    CHECK_FALSE(inlet_voltage_event({0, acquired, InletCircuit::AC}).has_value());
    const auto dc = value_of(inlet_voltage_event({12.5F, acquired, InletCircuit::DC}));
    const auto& sample = std::get<DcInletVoltage>(dc.payload);
    CHECK(sample.voltage_V == 12.5F);
    CHECK(sample.timestamp == acquired);
}

TEST_CASE("Inlet discharge and board feedback across a UTC step", "[evctl][inlet-clock]") {
    using namespace std::chrono_literals;
    TestFixture fx;
    auto ctx = fx.make_ctx();
    const auto origin = ctx->vars.power_withdrawn_at;
    const auto clock = [&](int elapsed, int utc) {
        return BoardEventTime{origin.since_boot + elapsed * 1s, origin.utc + utc * 1s};
    };
    ctx->allow_power_on(true, clock(1, 1));
    ctx->allow_power_on(false, clock(7, 4));

    SECTION("a zero acquired at five before withdrawal at four arrives at six") {
        const auto reading = [&](int acquired, BoardEventTime received) {
            Event event{DcInletVoltage{0, date::format("%FT%TZ", origin.utc + acquired * 1s)}};
            event.observed_at = received;
            EvCtlRuntime::apply_passthrough_vars(*ctx, event);
        };
        reading(5, clock(9, 6));
        CHECK_FALSE(ctx->vars.inlet_voltage.has_value());
        reading(8, clock(12, 9));
        CHECK(ctx->vars.inlet_voltage == 0);
    }

    SECTION("queued and one-shot PowerOff edges are ordered by receipt on the local board path") {
        Machine machine{std::make_unique<Done>(*ctx, true)};
        const auto off = [&](BoardEventTime received) {
            auto event = pilot_input(types::board_support_common::Event::PowerOff);
            event.observed_at = received;
            machine.feed(event);
        };
        off(clock(5, 5));
        CHECK(ctx->vars.awaiting_ac_power_off);
        ctx->vars.awaiting_ac_power_off = true;
        off(clock(8, 3));
        CHECK_FALSE(ctx->vars.awaiting_ac_power_off);
    }
}

namespace {
// A locked inlet in a state of the session's end, with force_unlock queued as EvCtlRuntime drains it.
struct ForceUnlockRig {
    TestFixture fx;
    std::unique_ptr<FsmContext> ctx = fx.make_ctx();
    std::vector<InletLock::Command> commands;
    std::unique_ptr<Machine> fsm;
    everest::lib::util::thread_safe_queue<Event> queue;

    explicit ForceUnlockRig(bool actuator = true) {
        if (actuator)
            ctx->inlet_lock = InletLock({}, [this](auto command) { commands.push_back(command); });
        ctx->inlet_lock.decide(InletLock::Hook::Plug, InletLock::Policy::LockOnPlug);
        ctx->update_inlet_lock(InletLockUpdate{InletLock::Raw::Locked});
    }
    void dc_session(InletLock::DcSession how) {
        ctx->vars.dc_sessions_on_plug.sessions[1] = how;
    }
    api::CommandAck force_unlock() {
        queue.push(Event{api::ForceUnlock{}});
        EvCtlRuntime::drain_step(fsm, *ctx, queue, false);
        return api::deserialize<api::CommandAck>(last_payload_for(fx.sink, fx.topics.everest_to_extern("command_ack")));
    }
    void deliver(Event event) {
        queue.push(std::move(event));
        EvCtlRuntime::drain_step(fsm, *ctx, queue, false);
    }
    api::InletLockReport report() const {
        return api::deserialize<api::InletLockReport>(
            last_payload_for(fx.sink, fx.topics.everest_to_extern("inlet_lock")));
    }
};
using Commands = std::vector<InletLock::Command>;
} // namespace

TEST_CASE("force_unlock frees the inlet after a DC session ended, without a reading", "[evctl][force-unlock]") {
    ForceUnlockRig rig;
    SECTION("ended by the charger") {
        rig.dc_session(InletLock::DcSession::StopAcknowledged);
    }
    SECTION("ended by communication loss, with only a reading from before the power withdrawal") {
        rig.dc_session(InletLock::DcSession::CommunicationLost);
        rig.ctx->observe_inlet_voltage(0.0, rig.ctx->vars.power_withdrawn_at);
    }
    rig.fsm = std::make_unique<Machine>(std::make_unique<Done>(*rig.ctx, false));
    REQUIRE(rig.commands == Commands{InletLock::Command::Lock});
    CHECK(rig.force_unlock().status == api::CommandAckStatus::Accepted);
    CHECK(rig.commands == Commands{InletLock::Command::Lock, InletLock::Command::Unlock});
    CHECK(rig.report().release == api::LockRelease::Forced);
}

TEST_CASE("force_unlock frees the inlet after an AC session whose PowerOff never came", "[evctl][force-unlock]") {
    ForceUnlockRig rig;
    rig.ctx->vars.awaiting_ac_power_off = true;
    rig.fsm = std::make_unique<Machine>(std::make_unique<Done>(*rig.ctx, true));
    REQUIRE(rig.commands == Commands{InletLock::Command::Lock});
    CHECK(rig.force_unlock().status == api::CommandAckStatus::Accepted);
    CHECK(rig.commands == Commands{InletLock::Command::Lock, InletLock::Command::Unlock});
}

TEST_CASE("force_unlock frees a latch in Plugged before any DC session started", "[evctl][force-unlock]") {
    ForceUnlockRig rig;
    rig.fsm = std::make_unique<Machine>(std::make_unique<Plugged>(*rig.ctx));
    REQUIRE(rig.fsm->get_current_state_id() == StateId::Plugged);
    SECTION("accepted with SLAC stalled") {
        CHECK(rig.force_unlock().status == api::CommandAckStatus::Accepted);
        CHECK(rig.commands == Commands{InletLock::Command::Lock, InletLock::Command::Unlock});
    }
    SECTION("rejected on a fresh 60 V reading") {
        rig.ctx->vars.inlet_voltage = 60.0;
        const auto ack = rig.force_unlock();
        CHECK(ack.status == api::CommandAckStatus::Rejected);
        CHECK(ack.reason == "inlet reads 60 V or more");
        CHECK(rig.commands == Commands{InletLock::Command::Lock});
    }
    SECTION("rejected once a DC session started on the plug") {
        rig.dc_session(InletLock::DcSession::StopAcknowledged);
        const auto ack = rig.force_unlock();
        CHECK(ack.status == api::CommandAckStatus::Rejected);
        CHECK(ack.reason == "session still active");
    }
}

TEST_CASE("A throwing force_unlock faults the FSM and the loop goes on", "[evctl][force-unlock][fault_isolation]") {
    ForceUnlockRig rig;
    rig.fsm = std::make_unique<Machine>(std::make_unique<Plugged>(*rig.ctx));
    rig.ctx->publish_inlet_lock();
    rig.fx.sink.fail_once_on = rig.fx.topics.everest_to_extern("inlet_lock");
    REQUIRE_NOTHROW(rig.force_unlock());
    REQUIRE(rig.fsm);
    CHECK(rig.fsm->get_current_state_id() == StateId::Faulted);
    rig.queue.push(Event{DisableCmd{}});
    EvCtlRuntime::drain_step(rig.fsm, *rig.ctx, rig.queue, false);
    REQUIRE(rig.fsm);
    CHECK(rig.fsm->get_current_state_id() == StateId::Disabled);
}

TEST_CASE("force_unlock is rejected while a session is active", "[evctl][force-unlock]") {
    ForceUnlockRig rig;
    SECTION("DC cable check") {
        set_mode(*rig.ctx, api::ChargeMode::DcIso2);
        rig.ctx->vars.iso_session_active = true;
        rig.fsm = std::make_unique<Machine>(std::make_unique<V2GNegotiating>(*rig.ctx));
        rig.dc_session(InletLock::DcSession::Started);
        rig.ctx->set_cp(types::ev_board_support::EvCpState::C);
        rig.ctx->allow_power_on(true);
        rig.ctx->vars.inlet_voltage = 0.0;
    }
    SECTION("DC session not yet ended in Done") {
        rig.fsm = std::make_unique<Machine>(std::make_unique<Done>(*rig.ctx, false));
        rig.dc_session(InletLock::DcSession::Started);
    }
    SECTION("AC charging") {
        ensure_session(*rig.ctx).selected = api::Selected{api::CarProtocol::IEC61851, api::CarService::AC, {}};
        rig.fsm = std::make_unique<Machine>(std::make_unique<Charging>(*rig.ctx));
        rig.ctx->allow_power_on(false);
    }
    const auto ack = rig.force_unlock();
    CHECK(ack.status == api::CommandAckStatus::Rejected);
    CHECK(ack.reason == "session still active");
    CHECK(rig.commands == Commands{InletLock::Command::Lock});
}

TEST_CASE("force_unlock is rejected after the session while the inlet may be live", "[evctl][force-unlock]") {
    ForceUnlockRig rig;
    rig.dc_session(InletLock::DcSession::StopAcknowledged);
    rig.fsm = std::make_unique<Machine>(std::make_unique<Done>(*rig.ctx, false));
    std::string reason;
    SECTION("power allowed") {
        rig.ctx->vars.power_allowed = true;
        reason = "power is on";
    }
    SECTION("board power on") {
        rig.ctx->vars.board_power_on = true;
        reason = "power is on";
    }
    SECTION("a fresh reading at 500 V") {
        rig.ctx->vars.inlet_voltage = 500.0;
        reason = "inlet reads 60 V or more";
    }
    SECTION("a fresh reading at -60 V") {
        rig.ctx->vars.inlet_voltage = -60.0;
        reason = "inlet reads 60 V or more";
    }
    const auto ack = rig.force_unlock();
    CHECK(ack.status == api::CommandAckStatus::Rejected);
    CHECK(ack.reason == reason);
    CHECK(rig.commands == Commands{InletLock::Command::Lock});
}

TEST_CASE("force_unlock retries an unlock the actuator reported failed", "[evctl][force-unlock]") {
    ForceUnlockRig rig;
    rig.dc_session(InletLock::DcSession::StopAcknowledged);
    rig.fsm = std::make_unique<Machine>(std::make_unique<Done>(*rig.ctx, false));
    REQUIRE(rig.force_unlock().status == api::CommandAckStatus::Accepted);
    rig.ctx->inlet_lock.failed(InletLock::Command::Unlock);
    CHECK(rig.force_unlock().status == api::CommandAckStatus::Accepted);
    CHECK(rig.commands == Commands{InletLock::Command::Lock, InletLock::Command::Unlock, InletLock::Command::Unlock});
}

TEST_CASE("force_unlock without an inlet actuator is rejected", "[evctl][force-unlock]") {
    ForceUnlockRig rig{false};
    rig.fsm = std::make_unique<Machine>(std::make_unique<Done>(*rig.ctx, true));
    const auto ack = rig.force_unlock();
    CHECK(ack.status == api::CommandAckStatus::Rejected);
    CHECK(ack.reason == "no inlet actuator");
    CHECK_FALSE(rig.report().release.has_value());
}

TEST_CASE("A simulated present voltage can hold the inlet but never release it", "[evctl][force-unlock]") {
    ForceUnlockRig rig;
    rig.fsm = std::make_unique<Machine>(std::make_unique<Done>(*rig.ctx, false));
    SECTION("below 60 V without a board reading") {
        rig.dc_session(InletLock::DcSession::StopAcknowledged);
        rig.deliver(Event{api::SetPresentValuesParams{0, {}}});
        CHECK(rig.commands == Commands{InletLock::Command::Lock});
    }
    SECTION("below 60 V after a live board reading") {
        rig.dc_session(InletLock::DcSession::Started);
        rig.deliver(Event{sample_inlet_voltage(400)});
        rig.dc_session(InletLock::DcSession::StopAcknowledged);
        rig.deliver(Event{api::SetPresentValuesParams{0, {}}});
        CHECK(rig.commands == Commands{InletLock::Command::Lock});
        const auto ack = rig.force_unlock();
        CHECK(ack.status == api::CommandAckStatus::Rejected);
        CHECK(ack.reason == "inlet reads 60 V or more");
    }
    SECTION("60 V or more after a safe board reading") {
        rig.dc_session(InletLock::DcSession::Started);
        rig.deliver(Event{sample_inlet_voltage(0)});
        rig.deliver(Event{api::SetPresentValuesParams{500, {}}});
        rig.dc_session(InletLock::DcSession::StopAcknowledged);
        rig.deliver(Event{api::SetPresentValuesParams{{}, 1000}});
        CHECK(rig.commands == Commands{InletLock::Command::Lock});
        CHECK(rig.force_unlock().reason == "inlet reads 60 V or more");
    }
}
