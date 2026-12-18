// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "../main/EvCtlRuntime.hpp"
#include "../main/FsmContext.hpp"
#include "../main/SocIntegrator.hpp"
#include "../main/states/BcbToggling.hpp"
#include "../main/states/Charging.hpp"
#include "../main/states/V2GNegotiating.hpp"
#include "TestFixture.hpp"

#include <everest/util/fsm/fsm.hpp>
#include <everest/util/queue/thread_safe_queue.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <array>
#include <fstream>
#include <memory>
#include <random>
#include <regex>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace module;
using namespace module::test;
namespace api = everest::lib::API::V1_0::types::ev_controller;
using Pilot = ::types::board_support_common::Event;
using Catch::Matchers::WithinAbs;

namespace {

constexpr double kAcTickWh = 16.0 * 230 * 3 / 3600;
constexpr double kDcTickWh = 80.0 * 400 / 3600;

struct Car {
    TestFixture fx;
    std::unique_ptr<FsmContext> ctx;
    std::unique_ptr<fsm::v2::FSM<StateBase>> fsm;
    everest::lib::util::thread_safe_queue<Event> queue;

    explicit Car(api::ChargeMode mode, api::CarService service = api::CarService::AC) {
        fx.profile["dc"]["target_current_a"] = 80;
        fx.profile["dc"]["target_voltage_v"] = 400;
        fx.profile["ac"]["max_discharge_power_w"] = 11040;
        fx.cfg.tick_interval_ms = 1000;
        ctx = fx.make_ctx();
        set_mode(*ctx, mode);
        if (service == api::CarService::AC_BPT || service == api::CarService::DC_BPT)
            ensure_session(*ctx).selected->service = service;
    }

    void start() {
        ctx->set_cp(::types::ev_board_support::EvCpState::C);
        fsm = std::make_unique<fsm::v2::FSM<StateBase>>(std::make_unique<Charging>(*ctx, Charging::Entry::CpClosed));
    }

    void feed(const Event& ev) {
        queue.push(ev);
        EvCtlRuntime::drain_step(fsm, *ctx, queue, false);
    }
    void pwm(float duty) {
        feed(Event{BspMeasurementPayload{duty, {}, {}}});
    }
    void board(Pilot event) {
        feed(pilot_input(event));
    }

    double tick() {
        const double before = ctx->vars.battery_charge_wh;
        soc_step(*ctx);
        return ctx->vars.battery_charge_wh - before;
    }

    PowerFlow flow() const {
        return ev_info().power_flow;
    }

    api::EvInfo ev_info() const {
        return api::deserialize<api::EvInfo>(last_payload_for(fx.sink, fx.topics.everest_to_extern("ev_info")));
    }

    double board_draw() const {
        const auto& records = fx.mocks.bsp.records;
        for (auto it = records.rbegin(); it != records.rend(); ++it) {
            const auto at = it->find("set_ac_max_current(current=");
            if (at != std::string::npos)
                return std::stod(it->substr(at + 27));
        }
        return 0;
    }
};

} // namespace

TEST_CASE("AC follows the pilot, the EV contactor feedback and an EV pause", "[evctl][power-flow]") {
    Car car{api::ChargeMode::AcIso2};
    car.ctx->vars.iso_session_active = true;
    car.start();
    CHECK(contains_substr(car.fx.mocks.bsp.records, "set_ac_max_current(current=0)"));

    car.pwm(50);
    CHECK(car.tick() == 0);
    CHECK(car.flow() == PowerFlow::AwaitingPower);
    CHECK(car.ev_info().target_current_a == 0);
    CHECK(car.board_draw() == 0);

    car.board(Pilot::PowerOn);
    CHECK_THAT(car.tick(), WithinAbs(kAcTickWh, 1e-6));
    CHECK(car.flow() == PowerFlow::Charging);
    CHECK(car.ev_info().target_current_a == 16);
    CHECK(car.board_draw() == 16);

    car.board(Pilot::PowerOff);
    CHECK(car.tick() == 0);
    CHECK(car.flow() == PowerFlow::AwaitingPower);
    CHECK(car.ev_info().target_current_a == 0);
    CHECK(car.board_draw() == 0);

    car.board(Pilot::PowerOn);
    REQUIRE_THAT(car.tick(), WithinAbs(kAcTickWh, 1e-6));
    car.pwm(100);
    CHECK(car.tick() == 0);
    CHECK(car.flow() == PowerFlow::NoPath);
    CHECK(car.ev_info().target_current_a == 0);
    CHECK(car.board_draw() == 0);

    car.pwm(50);
    CHECK_THAT(car.tick(), WithinAbs(kAcTickWh, 1e-6));
    CHECK(car.flow() == PowerFlow::Charging);

    car.feed(Event{EventKind::PauseSession});
    REQUIRE(car.ctx->vars.commanded_cp == ::types::ev_board_support::EvCpState::C);
    CHECK(car.tick() == 0);
    CHECK(car.flow() == PowerFlow::Held);
    CHECK(car.ev_info().target_current_a == 0);
    CHECK(car.board_draw() == 0);
}

TEST_CASE("AC holds at a 0 A limit, at a negative limit without BPT and at the target SoC", "[evctl][power-flow]") {
    Car car{api::ChargeMode::AcIso2};
    car.fx.profile["battery"]["target_soc_pct"] = 30.01;
    car.ctx = car.fx.make_ctx();
    set_mode(*car.ctx, api::ChargeMode::AcIso2);
    car.start();
    car.pwm(5);
    car.board(Pilot::PowerOn);

    car.feed(Event{IsoAcMaxCurrentEvt{0}});
    CHECK(car.tick() == 0);
    CHECK(car.flow() == PowerFlow::Held);
    CHECK(car.ev_info().target_current_a == 0);
    CHECK(car.board_draw() == 0);

    car.feed(Event{IsoAcMaxCurrentEvt{-10}});
    CHECK(car.tick() == 0);
    CHECK(car.flow() == PowerFlow::Held);
    CHECK(car.ev_info().target_current_a == 0);

    car.feed(Event{IsoAcMaxCurrentEvt{10}});
    CHECK_THAT(car.tick(), WithinAbs(10.0 * 230 * 3 / 3600, 1e-6));
    CHECK(car.flow() == PowerFlow::Charging);
    CHECK(car.ev_info().target_current_a == 10);
    CHECK(car.board_draw() == 10);

    for (int i = 0; i < 10; ++i)
        car.tick();
    CHECK(car.ctx->vars.soc_pct == 30.01f);
    CHECK(car.tick() == 0);
    CHECK(car.flow() == PowerFlow::Held);
    CHECK(car.ev_info().target_current_a == 0);
}

TEST_CASE("AC BPT discharges at a negative EVSE limit and holds at the minimum SoC", "[evctl][power-flow]") {
    Car car{api::ChargeMode::AcIso2, api::CarService::AC_BPT};
    car.fx.profile["battery"]["discharge_min_soc_pct"] = 29.99;
    car.ctx = car.fx.make_ctx();
    set_mode(*car.ctx, api::ChargeMode::AcIso2);
    ensure_session(*car.ctx).selected->service = api::CarService::AC_BPT;
    car.start();
    car.pwm(5);
    car.board(Pilot::PowerOn);
    car.feed(Event{IsoAcMaxCurrentEvt{-10}});
    CHECK_THAT(car.tick(), WithinAbs(-10.0 * 230 * 3 / 3600, 1e-6));
    CHECK(car.flow() == PowerFlow::Discharging);
    CHECK(car.ev_info().target_current_a == -10);
    for (int i = 0; i < 10; ++i)
        car.tick();
    CHECK(car.ctx->vars.soc_pct == 29.99f);
    CHECK(car.tick() == 0);
    CHECK(car.flow() == PowerFlow::Held);
    CHECK(car.ev_info().target_current_a == 0);
}

TEST_CASE("AC DER discharges at a negative EVSE limit", "[evctl][power-flow]") {
    const auto [mode, service] = GENERATE(std::pair{api::ChargeMode::AcIsoD20DerIec, api::CarService::AC_DER_IEC},
                                          std::pair{api::ChargeMode::AcIsoD20DerSae, api::CarService::AC_DER_SAE});
    Car car{mode};
    REQUIRE(car.ctx->vars.selected()->service == service);
    car.start();
    car.pwm(5);
    car.board(Pilot::PowerOn);
    car.feed(Event{IsoAcMaxCurrentEvt{-10}});
    CHECK_THAT(car.tick(), WithinAbs(-10.0 * 230 * 3 / 3600, 1e-6));
    CHECK(car.flow() == PowerFlow::Discharging);
    CHECK(car.ev_info().target_current_a == -10);
}

TEST_CASE("DC with PowerOn at CableCheck holds after PowerDelivery until current flows", "[evctl][power-flow]") {
    Car car{api::ChargeMode::DcIso2};
    car.fsm = std::make_unique<fsm::v2::FSM<StateBase>>(std::make_unique<V2GNegotiating>(*car.ctx));
    car.feed(Event{IsoNegotiationEvt{IsoMilestone::PowerReady}});
    REQUIRE(car.ctx->vars.commanded_cp == ::types::ev_board_support::EvCpState::C);

    car.board(Pilot::PowerOn);
    car.feed(Event{DcEvsePresentCurrentPayload{0}});
    CHECK(car.tick() == 0);
    CHECK(car.flow() == PowerFlow::NoPath);

    car.feed(Event{IsoDcPowerOnEvt{}});
    REQUIRE(car.fsm->get_current_state_id() == StateId::Charging);
    CHECK(car.flow() == PowerFlow::Held);
    CHECK(car.tick() == 0);
    CHECK(car.ev_info().target_current_a == 0);

    car.feed(Event{DcEvsePresentCurrentPayload{80}});
    CHECK_THAT(car.tick(), WithinAbs(kDcTickWh, 1e-3));
    CHECK(car.flow() == PowerFlow::Charging);
    CHECK(car.ev_info().target_current_a == 80);
}

TEST_CASE("DC opens the path when PowerDelivery stops or the session ends with CP still C", "[evctl][power-flow]") {
    Car car{api::ChargeMode::DcIso2};
    car.start();
    car.feed(Event{IsoDcPowerOnEvt{}});
    car.board(Pilot::PowerOn);
    REQUIRE(car.flow() == PowerFlow::Charging);
    REQUIRE(car.ctx->vars.commanded_cp == ::types::ev_board_support::EvCpState::C);

    SECTION("PowerDelivery stop") {
        car.feed(Event{IsoPowerDeliveryStoppedEvt{}});
        CHECK(car.flow() == PowerFlow::NoPath);
        CHECK(car.tick() == 0);
    }
    SECTION("V2G session finished") {
        EvCtlRuntime::apply_passthrough_vars(*car.ctx, Event{IsoV2GFinishedEvt{}});
        CHECK(car.ctx->power_flow() == PowerFlow::NoPath);
    }
}

TEST_CASE("DC with PowerOn after PowerDelivery follows the EV contactor feedback and the measured current",
          "[evctl][power-flow]") {
    Car car{api::ChargeMode::DcIso2, api::CarService::DC_BPT};
    car.start();
    car.feed(Event{IsoDcPowerOnEvt{}});
    CHECK(car.tick() == 0);
    CHECK(car.flow() == PowerFlow::AwaitingPower);
    CHECK(car.ev_info().target_current_a == 0);

    car.board(Pilot::PowerOn);
    CHECK_THAT(car.tick(), WithinAbs(kDcTickWh, 1e-3));
    CHECK(car.flow() == PowerFlow::Charging);
    CHECK(car.ev_info().target_current_a == 80);
    CHECK(car.ev_info().target_voltage_v == 400);

    car.feed(Event{DcEvsePresentCurrentPayload{0}});
    CHECK(car.tick() == 0);
    CHECK(car.flow() == PowerFlow::Held);

    car.feed(Event{DcEvsePresentCurrentPayload{-80}});
    CHECK_THAT(car.tick(), WithinAbs(-kDcTickWh, 1e-3));
    CHECK(car.flow() == PowerFlow::Discharging);
    CHECK(car.ev_info().target_current_a < 0);

    car.feed(Event{DcEvsePresentCurrentPayload{80}});
    REQUIRE_THAT(car.tick(), WithinAbs(kDcTickWh, 1e-3));
    car.board(Pilot::PowerOff);
    CHECK(car.tick() == 0);
    CHECK(car.flow() == PowerFlow::AwaitingPower);
    CHECK(car.ev_info().target_current_a == 0);
}

TEST_CASE("PowerOff and PWM off between ticks drop the board draw and ev_info at once", "[evctl][power-flow]") {
    Car car{api::ChargeMode::AcIso2};
    car.start();
    car.pwm(5);
    car.board(Pilot::PowerOn);
    car.tick();
    REQUIRE(car.flow() == PowerFlow::Charging);
    REQUIRE(car.board_draw() == 16);

    car.board(Pilot::PowerOff);
    CHECK(car.flow() == PowerFlow::AwaitingPower);
    CHECK(car.board_draw() == 0);

    car.board(Pilot::PowerOn);
    REQUIRE(car.board_draw() == 16);
    car.pwm(100);
    CHECK(car.flow() == PowerFlow::NoPath);
    CHECK(car.board_draw() == 0);
}

TEST_CASE("A state deadline that closes the pilot publishes the new power flow", "[evctl][power-flow]") {
    Car car{api::ChargeMode::AcIso2};
    car.ctx->vars.pwm_duty_cycle = 5;
    car.ctx->vars.board_power_on = true;
    car.ctx->vars.bcb_remaining = 2;
    car.fsm = std::make_unique<fsm::v2::FSM<StateBase>>(std::make_unique<BcbToggling>(*car.ctx));
    car.ctx->update_power_flow();
    REQUIRE(car.ctx->vars.commanded_cp == ::types::ev_board_support::EvCpState::B);
    car.ctx->publish_e2m_ev_info();
    REQUIRE(car.flow() == PowerFlow::NoPath);

    EvCtlRuntime::state_timer_step(car.fsm, *car.ctx);

    REQUIRE(car.ctx->vars.commanded_cp == ::types::ev_board_support::EvCpState::C);
    CHECK(car.flow() == PowerFlow::Held);
}

TEST_CASE("A stop sends the 0 A draw before it withdraws power and opens the pilot", "[evctl][power-flow]") {
    Car car{api::ChargeMode::AcIso2};
    car.start();
    car.pwm(5);
    car.board(Pilot::PowerOn);
    REQUIRE(car.board_draw() == 16);
    car.fx.mocks.bsp.clear();

    car.feed(Event{EventKind::StopSession});

    REQUIRE(car.fsm->get_current_state_id() == StateId::Done);
    const auto& records = car.fx.mocks.bsp.records;
    REQUIRE(records.size() >= 3);
    CHECK(std::vector<std::string>(records.begin(), records.begin() + 3) ==
          std::vector<std::string>{"set_ac_max_current(current=0)", "allow_power_on(value=false)",
                                   "set_cp_state(cp_state=B)"});
}

namespace {
std::set<std::pair<std::string, std::string>> diagram_edges() {
    std::ifstream file{POWER_FLOW_DIAGRAM};
    REQUIRE(file);
    const std::regex edge{R"(^\s*(\w+) --> (\w+))"};
    std::set<std::pair<std::string, std::string>> edges;
    std::smatch m;
    for (std::string line; std::getline(file, line);)
        if (std::regex_search(line, m, edge))
            edges.emplace(m[1], m[2]);
    return edges;
}

std::string name(PowerFlow state) {
    auto text = api::serialize(state);
    text.erase(std::remove(text.begin(), text.end(), '"'), text.end());
    return text;
}
} // namespace

TEST_CASE("Each power flow transition follows one input change", "[evctl][power-flow][transitions]") {
    std::vector<PowerFlowInputs> all;
    for (int bits = 0; bits < 16; ++bits)
        for (const float current : {-10.0F, 0.0F, 16.0F})
            all.push_back({(bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0, (bits & 8) != 0, current});
    const auto one_change = [](const PowerFlowInputs& a, const PowerFlowInputs& b) {
        return (a.path != b.path) + (a.contactor_closed != b.contactor_closed) + (a.drawing != b.drawing) +
                   (a.bpt != b.bpt) + (a.current_a != b.current_a) ==
               1;
    };
    std::set<std::pair<std::string, std::string>> reachable;
    for (const auto& from : all) {
        const auto state = next_power_flow(from);
        CHECK(flowing_current_a(state, from) ==
              (state == PowerFlow::Charging || state == PowerFlow::Discharging ? from.current_a : 0));
        for (const auto& to : all) {
            const auto next = next_power_flow(to);
            if (next != state && one_change(from, to))
                reachable.emplace(name(state), name(next));
        }
    }
    const auto drawn = diagram_edges();
    for (const auto& edge : drawn) {
        INFO(edge.first << " --> " << edge.second);
        CHECK(reachable.count(edge) == 1);
    }
    std::set<std::pair<std::string, std::string>> not_drawn;
    for (const auto& edge : reachable)
        if (drawn.count(edge) == 0)
            not_drawn.insert(edge);
    // A conforming charger does not start a BPT discharge before PowerDelivery.
    CHECK(not_drawn == std::set<std::pair<std::string, std::string>>{{"NoPath", "Discharging"}});
}

TEST_CASE("Power flow invariants hold over random sessions", "[evctl][power-flow][random]") {
    const auto seed = GENERATE(1u, 2u, 3u);
    const bool ac = GENERATE(true, false);
    INFO("seed " << seed << (ac ? " AC" : " DC"));
    std::mt19937 rng{seed};
    const auto pick = [&rng](int lo, int hi) { return std::uniform_int_distribution<int>{lo, hi}(rng); };
    Car car{ac ? api::ChargeMode::AcIso2 : api::ChargeMode::DcIso2,
            ac ? api::CarService::AC_BPT : api::CarService::DC_BPT};
    car.start();
    if (!ac)
        car.feed(Event{IsoDcPowerOnEvt{}});
    std::set<PowerFlow> seen;
    for (int step = 0; step < 3000; ++step) {
        if (step % 200 == 0) {
            car.ctx->vars.soc_pct = 50;
            car.ctx->vars.battery_charge_wh = car.ctx->vars.battery_capacity_wh / 2;
        }
        switch (pick(0, 3)) {
        case 0:
            car.board(pick(0, 1) ? Pilot::PowerOn : Pilot::PowerOff);
            break;
        case 1:
            if (ac)
                car.pwm(static_cast<float>(std::array{0, 5, 25, 50, 100}[pick(0, 4)]));
            else
                car.feed(Event{DcEvseLimitsEvt{static_cast<float>(pick(0, 200)), {}}});
            break;
        default:
            if (ac)
                car.feed(Event{IsoAcMaxCurrentEvt{static_cast<float>(pick(-16, 32))}});
            else
                car.feed(Event{DcEvsePresentCurrentPayload{static_cast<float>(pick(-100, 100))}});
            break;
        }
        INFO("step " << step);
        const double energy = car.tick();
        const auto info = car.ev_info();
        const auto flow = info.power_flow;
        REQUIRE(car.ctx->vars.published_power_flow == flow);
        seen.insert(flow);
        if (energy > 0)
            REQUIRE(flow == PowerFlow::Charging);
        if (energy < 0)
            REQUIRE(flow == PowerFlow::Discharging);
        if (flow == PowerFlow::Charging)
            REQUIRE((ac ? info.target_current_a > 0 : info.target_current_a >= 0));
        else if (flow == PowerFlow::Discharging)
            REQUIRE((ac ? info.target_current_a < 0 : info.target_current_a <= 0));
        else
            REQUIRE(info.target_current_a == 0);
        if (ac)
            REQUIRE_THAT(car.board_draw(), WithinAbs(info.target_current_a, 1e-3));
        else
            REQUIRE(car.board_draw() == 0);
    }
    CHECK(seen.size() == (ac ? 5 : 4));
}
