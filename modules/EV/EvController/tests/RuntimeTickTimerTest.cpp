// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
//
// Composition coverage for the three EvCtlRuntime timer-fd handlers. Each step they
// drive is unit-covered elsewhere; what is pinned here is the composition, above all
// that on_tick advances the ramp AND integrates SoC in a single fire rather than one
// or the other. These call EvCtlRuntime::tick_step and ::apply_passthrough_vars, the
// same definitions the runtime's handlers call, so breaking the production composition
// reds these tests. EvCtlRuntime itself is not unit-constructible without a live
// framework EvController&, so epoll registration, fd flush and exception isolation stay
// in the SIL smokes.

#include "../main/CurvePlayer.hpp"
#include "../main/EvCtlRuntime.hpp"
#include "../main/EventDispatch.hpp"
#include "../main/FsmContext.hpp"
#include "../main/RampInterpolator.hpp"
#include "../main/SocIntegrator.hpp"
#include "../main/states/Charging.hpp"
#include "../main/states/Disabled.hpp"
#include "TestFixture.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <everest/util/fsm/fsm.hpp>
#include <everest/util/queue/thread_safe_queue.hpp>
#include <everest_api_types/ev_controller/codec.hpp>

#include <algorithm>
#include <chrono>
#include <memory>
#include <string>
#include <vector>

using namespace module;
using namespace module::test;
namespace api = everest::lib::API::V1_0::types::ev_controller;

namespace {

bool any_substr(const std::vector<std::string>& records, const std::string& needle) {
    return std::any_of(records.begin(), records.end(),
                       [&](const std::string& r) { return r.find(needle) != std::string::npos; });
}

} // namespace

TEST_CASE("apply_passthrough_vars routes DC present current/voltage into vars", "[evctl][runtime][passthrough]") {
    SECTION("DcEvsePresentCurrentPayload populates the live-current optional") {
        TestFixture fx;
        auto ctx = fx.make_ctx();
        REQUIRE_FALSE(ctx->vars.evse_dc_present_current_a.has_value());

        EvCtlRuntime::apply_passthrough_vars(*ctx, Event{DcEvsePresentCurrentPayload{75.0}});

        REQUIRE(ctx->vars.evse_dc_present_current_a.has_value());
        CHECK(value_of(ctx->vars.evse_dc_present_current_a) == 75.0f);
    }

    SECTION("DcEvsePresentVoltagePayload writes dc_present_voltage_v") {
        TestFixture fx;
        auto ctx = fx.make_ctx();

        EvCtlRuntime::apply_passthrough_vars(*ctx, Event{DcEvsePresentVoltagePayload{550.0}});

        CHECK(ctx->vars.dc_present_voltage_v == 550.0f);
    }

    SECTION("IsoV2GFinished clears iso_session_active before the FSM feed") {
        TestFixture fx;
        auto ctx = fx.make_ctx();
        // A live session is in progress; the pre-feed pass must clear it so a
        // deferred resume in Paused is released on the same on_wake iteration.
        ctx->vars.iso_session_active = true;

        EvCtlRuntime::apply_passthrough_vars(*ctx, Event{IsoV2GFinishedEvt{}});

        CHECK_FALSE(ctx->vars.iso_session_active);
    }
}

TEST_CASE("on_tick composition advances ramp and integrates SoC in one fire", "[evctl][runtime][tick]") {
    using Catch::Matchers::WithinAbs;

    SECTION("a single tick both steps the ramp and accumulates charge") {
        TestFixture fx;
        fx.profile["ac"]["nominal_voltage"] = 230.0;
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        ctx->vars.charging_current_a = 6.0f;
        ctx->vars.three_phases = false;
        ctx->vars.pwm_duty_cycle = 5;

        const auto t0 = std::chrono::steady_clock::time_point{std::chrono::milliseconds{10000}};
        ActiveRamp r;
        r.start_a = 6.0f;
        r.target_a = 16.0f;
        r.three_phases = false;
        r.start_at = t0;
        r.end_at = t0 + std::chrono::milliseconds{1000};
        ctx->vars.active_ramp = r;
        const float charge_before = ctx->vars.battery_charge_wh;

        power_flowing(*ctx);
        EvCtlRuntime::tick_step(*ctx, t0 + std::chrono::milliseconds{500});

        CHECK(any_substr(fx.mocks.bsp.records, "set_ac_max_current(current="));
        CHECK(ctx->vars.active_ramp.has_value());
        CHECK(ctx->vars.battery_charge_wh > charge_before);
    }

    SECTION("tick with no ramp still integrates SoC (ramp step is the no-op half)") {
        TestFixture fx;
        fx.profile["ac"]["nominal_voltage"] = 230.0;
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIso2);
        ctx->vars.charging_current_a = 16.0f;
        ctx->vars.three_phases = true;
        ctx->vars.pwm_duty_cycle = 5;
        REQUIRE_FALSE(ctx->vars.active_ramp.has_value());
        const float charge_before = ctx->vars.battery_charge_wh;

        power_flowing(*ctx);
        EvCtlRuntime::tick_step(*ctx, std::chrono::steady_clock::now());

        CHECK(ctx->vars.battery_charge_wh > charge_before);
        CHECK(any_substr(fx.mocks.bsp.records, "set_ac_max_current(current=16)"));
    }

    SECTION("final ramp tick snaps to target then SoC integrates at the target current") {
        TestFixture fx;
        fx.profile["ac"]["nominal_voltage"] = 230.0;
        fx.cfg.tick_interval_ms = 1000;
        auto ctx = fx.make_ctx();
        set_mode(*ctx, api::ChargeMode::AcIec);
        ctx->vars.charging_current_a = 6.0f;
        ctx->vars.three_phases = false;
        ctx->vars.pwm_duty_cycle = 5;

        const auto t0 = std::chrono::steady_clock::time_point{std::chrono::milliseconds{20000}};
        ActiveRamp r;
        r.start_a = 6.0f;
        r.target_a = 16.0f;
        r.three_phases = false;
        r.start_at = t0;
        r.end_at = t0 + std::chrono::milliseconds{1000};
        ctx->vars.active_ramp = r;
        const float charge_before = ctx->vars.battery_charge_wh;

        power_flowing(*ctx);
        EvCtlRuntime::tick_step(*ctx, t0 + std::chrono::milliseconds{2000});

        CHECK_FALSE(ctx->vars.active_ramp.has_value());
        CHECK(std::abs(ctx->vars.charging_current_a - 16.0f) < 0.01f);
        CHECK(ctx->vars.battery_charge_wh > charge_before);
    }
}

TEST_CASE("on_curve_timer composition reaches the dispatcher", "[evctl][runtime][curve-timer]") {
    SECTION("firing the curve timer flushes the next scheduled step") {
        TestFixture fx;
        auto ctx = fx.make_ctx();

        ctx->curve.append_steps({{std::chrono::milliseconds(30000), Event{api::SetChargingCurrentParams{}}}}, false,
                                *ctx);
        REQUIRE(fx.timer.enqueued_events.empty());
        REQUIRE(ctx->curve.active());

        ctx->curve.on_timer_fire(*ctx);

        REQUIRE(fx.timer.enqueued_events.size() == 1);
        CHECK(kind_of(fx.timer.enqueued_events[0]) == EventKind::SetChargingCurrent);
        CHECK_FALSE(ctx->curve.active());
    }

    SECTION("curve timer fire while idle is a no-op (matches handler guard semantics)") {
        TestFixture fx;
        auto ctx = fx.make_ctx();
        REQUIRE_FALSE(ctx->curve.active());

        ctx->curve.on_timer_fire(*ctx);

        CHECK(fx.timer.enqueued_events.empty());
        CHECK(fx.timer.curve_timer_arms.empty());
    }
}

TEST_CASE("on_state_timer composition feeds a StateDeadlineEvt to the FSM", "[evctl][runtime][state-timer]") {
    SECTION("StateDeadlineEvt routed through the fault-isolating feed seam") {
        TestFixture fx;
        auto ctx = fx.make_ctx();

        // Build a real FSM (Disabled is the runtime's initial state) so the
        // state-timer body can be replayed verbatim:
        //   Event ev{StateDeadlineEvt{}};
        //   feed_with_fault_isolation(fsm, *ctx, ev);
        auto fsm = std::make_unique<fsm::v2::FSM<StateBase>>(std::make_unique<Disabled>(*ctx));

        Event ev{StateDeadlineEvt{}};
        REQUIRE_NOTHROW(feed_with_fault_isolation(fsm, *ctx, ev));
        REQUIRE(fsm);
        CHECK(fsm->get_current_state_id() == StateId::Disabled);
    }
}

TEST_CASE("publish_passthrough_external publishes an iso_session_event per lifecycle edge",
          "[evctl][runtime][iso-session-event]") {
    using ISEK = api::IsoSessionEventKind;

    const auto publishes_kind = [](const Event& ev, ISEK expected) {
        TestFixture fx;
        auto ctx = fx.make_ctx();
        const auto topic = fx.topics.everest_to_extern("iso_session_event");

        EvCtlRuntime::publish_passthrough_external(*ctx, ev, false);

        REQUIRE(topic_recorded(fx.sink, topic));
        return api::deserialize<api::IsoSessionEvent>(payload_for(fx.sink, topic)).kind == expected;
    };

    SECTION("every mapped lifecycle edge reaches the e2m topic with its own kind") {
        CHECK(publishes_kind(Event{IsoNegotiationEvt{IsoMilestone::PowerReady}}, ISEK::PowerReady));
        CHECK(publishes_kind(Event{IsoDcPowerOnEvt{}}, ISEK::DcPowerOn));
        CHECK(publishes_kind(Event{IsoStopFromChargerEvt{}}, ISEK::StopFromCharger));
        CHECK(publishes_kind(Event{IsoPauseFromChargerEvt{}}, ISEK::PauseFromCharger));
        CHECK(publishes_kind(Event{IsoV2GFinishedEvt{}}, ISEK::V2GFinished));
    }

    SECTION("an unmapped event publishes no iso_session_event") {
        TestFixture fx;
        auto ctx = fx.make_ctx();
        const auto topic = fx.topics.everest_to_extern("iso_session_event");

        EvCtlRuntime::publish_passthrough_external(*ctx, Event{DcEvsePresentVoltagePayload{400.0}}, false);

        CHECK_FALSE(topic_recorded(fx.sink, topic));
    }

    SECTION("the DC present values ride along when they are known") {
        TestFixture fx;
        auto ctx = fx.make_ctx();
        ctx->vars.dc_present_voltage_v = 410.0f;
        ctx->vars.evse_dc_present_current_a = 125.0f;
        const auto topic = fx.topics.everest_to_extern("iso_session_event");

        EvCtlRuntime::publish_passthrough_external(*ctx, Event{IsoDcPowerOnEvt{}}, false);

        const auto decoded = api::deserialize<api::IsoSessionEvent>(payload_for(fx.sink, topic));
        REQUIRE(decoded.dc_voltage_v.has_value());
        CHECK(value_of(decoded.dc_voltage_v) == 410.0f);
        REQUIRE(decoded.dc_current_a.has_value());
        CHECK(value_of(decoded.dc_current_a) == 125.0f);
    }
}

TEST_CASE("on_wake drains only the events queued when it runs", "[evctl][runtime][drain]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    set_mode(*ctx, api::ChargeMode::AcIso2);
    ctx->vars.charging_current_a = 16.0f;
    power_flowing(*ctx);
    ctx->vars.pwm_duty_cycle = 5;
    auto fsm = std::make_unique<fsm::v2::FSM<StateBase>>(std::make_unique<Charging>(*ctx));
    everest::lib::util::thread_safe_queue<Event> queue;

    auto count = [&](const std::string& needle) {
        return std::count_if(fx.mocks.bsp.records.begin(), fx.mocks.bsp.records.end(),
                             [&](const std::string& r) { return r.find(needle) != std::string::npos; });
    };

    SECTION("an event published while the step runs waits for the next step") {
        // A peer publishes while the loop is inside a blocking board call. Draining it in the
        // same step would keep the loop from the tick fd for as long as peers keep publishing.
        auto set_ac_max_current = ctx->peer_actions.bsp.set_ac_max_current;
        bool published = false;
        ctx->peer_actions.bsp.set_ac_max_current = [&](float a) {
            set_ac_max_current(a);
            if (!published) {
                published = true;
                queue.push(Event{IsoAcMaxCurrentEvt{8.0f}});
            }
        };
        fx.mocks.bsp.clear();
        queue.push(Event{IsoAcMaxCurrentEvt{10.0f}});

        EvCtlRuntime::drain_step(fsm, *ctx, queue, false);

        CHECK(count("set_ac_max_current(current=10)") == 1);
        CHECK(count("set_ac_max_current(current=8)") == 0);
        CHECK(queue.try_pop().has_value());
    }

    SECTION("only the newest of the queued AC limits reaches the board") {
        fx.mocks.bsp.clear();
        ::types::iso15118::AcTargetPower tp{};
        tp.target_active_power = 3 * 230.0f * 10.0f;
        queue.push(Event{IsoAcMaxCurrentEvt{0.0f}});
        queue.push(Event{IsoAcTargetPowerEvt{tp}});
        queue.push(Event{IsoAcMaxCurrentEvt{14.0f}});

        EvCtlRuntime::drain_step(fsm, *ctx, queue, false);

        CHECK(count("set_ac_max_current") == 1);
        CHECK(count("set_ac_max_current(current=14)") == 1);
        CHECK(value_of(ctx->vars.evse_ac_max_current_a) == 14.0f);
    }

    SECTION("a limit equal to the one applied makes no board call") {
        queue.push(Event{IsoAcMaxCurrentEvt{10.0f}});
        EvCtlRuntime::drain_step(fsm, *ctx, queue, false);
        fx.mocks.bsp.clear();

        queue.push(Event{IsoAcMaxCurrentEvt{10.0f}});
        EvCtlRuntime::drain_step(fsm, *ctx, queue, false);

        CHECK(fx.mocks.bsp.records.empty());

        queue.push(Event{IsoAcMaxCurrentEvt{12.0f}});
        EvCtlRuntime::drain_step(fsm, *ctx, queue, false);

        CHECK(fx.mocks.bsp.records == std::vector<std::string>{"set_ac_max_current(current=12)"});
    }
}

TEST_CASE("Late inlet lock failure withdraws power and reports the local reason", "[evctl][runtime][inlet]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->inlet_lock = InletLock({}, [](InletLock::Command) {});
    ctx->inlet_lock.decide(InletLock::Hook::Plug, InletLock::Policy::LockOnPlug);
    REQUIRE(ctx->inlet_lock.power_permitted());
    EvCtlRuntime::apply_passthrough_vars(*ctx, Event{InletLockUpdate{InletLockUpdate::Error::LockFailed}});
    CHECK_FALSE(ctx->inlet_lock.power_permitted());
    CHECK(any_substr(fx.mocks.bsp.records, "allow_power_on(value=false)"));
    const auto fault = nlohmann::json::parse(last_payload_for(fx.sink, fx.topics.everest_to_extern("fault")));
    CHECK(fault.at("type") == "InletLock");
    CHECK(fault.at("reason") == "inlet_lock_failed");
}
