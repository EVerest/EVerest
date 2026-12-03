// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "../main/ev_managerImpl.hpp"
#include "../main/states/Charging.hpp"
#include "../main/states/Plugged.hpp"
#include "../main/states/Unplugged.hpp"
#include "TestFixture.hpp"
#include <ModuleAdapterStub.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <everest/util/async/monitor.hpp>
#include <everest/util/fsm/fsm.hpp>
#include <everest_api_types/ev_controller/codec.hpp>
#include <stdexcept>
#include <utility>

using namespace module;
using namespace module::test;
namespace api = API_types::ev_controller;

namespace {
Event pwm(float duty) {
    BspMeasurementPayload measurement{};
    measurement.cp_pwm_duty_cycle = duty;
    return Event{measurement};
}
} // namespace

TEST_CASE("EvController pilot ISO waits for the 5 percent band", "[evctl][start-rules]") {
    const auto duty = GENERATE(0.0f, 4.0f, 4.1f, 5.0f, 6.9f, 7.0f, 97.0f, 100.0f);
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->pending_car = merge_patch(ctx->pending_car, car_patch("ISO15118_2", "DC"));
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    machine.feed(fx.timer.enqueued_events.back());
    REQUIRE(machine.get_current_state_id() == StateId::Plugged);
    CHECK(fx.mocks.slac.records.empty());
    machine.feed(pwm(duty));
    const bool matching = duty > 4 && duty < 7;
    CHECK(machine.get_current_state_id() == (matching ? StateId::SlacMatching : StateId::Plugged));
    CHECK(contains_substr(fx.mocks.slac.records, "trigger_matching()") == matching);
}

TEST_CASE("EvController AC ISO matches on pilot B with or without PWM", "[evctl][start-rules]") {
    // EvManager's iso_wait_slac_matched triggers matching on CP B, C or D alone
    // (car_simulation.cpp:116-120, 444-462), so X1 (100 %) starts SLAC too.
    const auto mode = GENERATE(api::ChargeMode::AcIso2, api::ChargeMode::AcIsoD20);
    const auto duty = GENERATE(0.0f, 4.1f, 5.0f, 7.0f, 50.0f, 96.9f, 97.0f, 100.0f);
    TestFixture fx;
    auto ctx = fx.make_ctx();
    if (mode == api::ChargeMode::AcIso2)
        ctx->pending_car = merge_patch(ctx->pending_car, car_patch("ISO15118_2", "AC"));
    if (mode == api::ChargeMode::AcIsoD20)
        ctx->pending_car = merge_patch(ctx->pending_car, car_patch("ISO15118_20", "AC"));
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    machine.feed(fx.timer.enqueued_events.back());
    REQUIRE(machine.get_current_state_id() == StateId::Plugged);
    machine.feed(pwm(duty));
    CHECK(machine.get_current_state_id() == StateId::SlacMatching);
    CHECK_FALSE(ctx->vars.session->selected);
    CHECK(contains_substr(fx.mocks.slac.records, "trigger_matching()"));
    CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=true)"));
}

TEST_CASE("EvController AC ISO never falls back to AcIec", "[evctl][start-rules]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->pending_car = merge_patch(ctx->pending_car, car_patch("ISO15118_2", "AC"));
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    machine.feed(fx.timer.enqueued_events.back());
    machine.feed(pwm(50));
    machine.feed(Event{StateDeadlineEvt{}});
    CHECK(machine.get_current_state_id() != StateId::Charging);
    CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=true)"));
}

TEST_CASE("EvController nominal PWM bounds the DC ISO wait", "[evctl][start-rules]") {
    const auto mode = GENERATE(api::ChargeMode::DcIso2, api::ChargeMode::DcIsoD20);
    TestFixture fx;
    auto ctx = fx.make_ctx();
    if (mode == api::ChargeMode::DcIso2)
        ctx->pending_car = merge_patch(ctx->pending_car, car_patch("ISO15118_2", "DC"));
    if (mode == api::ChargeMode::DcIsoD20)
        ctx->pending_car = merge_patch(ctx->pending_car, car_patch("ISO15118_20", "DC"));
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    machine.feed(fx.timer.enqueued_events.back());
    REQUIRE(machine.get_current_state_id() == StateId::Plugged);
    CHECK(fx.timer.state_timer_arms.empty());
    machine.feed(pwm(50));
    machine.feed(pwm(60));
    REQUIRE(fx.timer.state_timer_arms == std::vector<std::chrono::milliseconds>{std::chrono::seconds(10)});
    machine.feed(Event{StateDeadlineEvt{}});
    CHECK(machine.get_current_state_id() == StateId::NoCommonMode);
    CHECK(api::deserialize<api::NoCommonMode>(payload_for(fx.sink, fx.topics.everest_to_extern("no_common_mode")))
              .reason == api::MismatchReason::NoHlcOffer);
    CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=true)"));
    CHECK(fx.mocks.slac.records.empty());
    CHECK_FALSE(contains_substr(fx.mocks.iso.records, "start_charging"));
}

TEST_CASE("EvController 5 percent PWM cancels the DC wait", "[evctl][start-rules]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->pending_car = merge_patch(ctx->pending_car, car_patch("ISO15118_2", "DC"));
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    machine.feed(fx.timer.enqueued_events.back());
    machine.feed(pwm(50));
    REQUIRE(fx.timer.state_timer_arms.size() == 1);
    const auto cancels = fx.timer.state_timer_cancels;
    machine.feed(pwm(5));
    CHECK(machine.get_current_state_id() == StateId::SlacMatching);
    CHECK_FALSE(ctx->vars.session->selected);
    CHECK(fx.timer.state_timer_cancels == cancels + 1);
    CHECK(fx.timer.state_timer_arms ==
          std::vector<std::chrono::milliseconds>{std::chrono::seconds(10), std::chrono::seconds(20)});
    CHECK_FALSE(contains_substr(fx.mocks.bsp.records, "allow_power_on(value=true)"));
}

namespace {
void drain_enqueued(TestFixture& fx, fsm::v2::FSM<StateBase>& machine) {
    while (!fx.timer.enqueued_events.empty()) {
        auto ev = std::move(fx.timer.enqueued_events.front());
        fx.timer.enqueued_events.erase(fx.timer.enqueued_events.begin());
        machine.feed(std::move(ev));
    }
}

void stop_and_finish(TestFixture& fx, fsm::v2::FSM<StateBase>& machine, Event stop) {
    const auto end_state = kind_of(stop) == EventKind::StopSession ? StateId::Done : StateId::Plugged;
    machine.feed(std::move(stop));
    REQUIRE(machine.get_current_state_id() == StateId::Stopping);
    machine.feed(Event{IsoV2GFinishedEvt{}});
    REQUIRE(machine.get_current_state_id() == end_state);
    drain_enqueued(fx, machine);
}
} // namespace

// EvManager's arm_restart_after_charger_stop (car_simulation.cpp:720) waits for
// the session to end, sleeps 2 s, then waits for running PWM before SLAC. There
// is no gap rule: a charger that resumes within its retain window may never
// drop its PWM.
TEST_CASE("EvController restarts 2 s after a charger stop on PWM still running", "[evctl][start-rules][restart]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    auto session = car_patch("ISO15118_2", "DC");
    session.edits["payment"] = {"EIM"};
    ctx->pending_car = merge_patch(ctx->pending_car, session);
    set_mode(*ctx, api::ChargeMode::DcIso2);
    fsm::v2::FSM<StateBase> machine{std::make_unique<Charging>(*ctx)};
    fx.mocks.slac.clear();
    machine.feed(pwm(5.0f));
    fx.timer.state_timer_arms.clear();

    stop_and_finish(fx, machine, Event{IsoStopFromChargerEvt{}});

    CHECK(fx.timer.state_timer_arms.back() == std::chrono::seconds{2});
    REQUIRE(ctx->car().protocols.front() == api::CarProtocol::ISO15118_2);
    CHECK(ctx->car().payment == std::vector<api::CarPayment>{api::CarPayment::EIM});
    CHECK(fx.mocks.slac.records == std::vector<std::string>{"reset()"});
    machine.feed(pwm(5.0f));
    CHECK(machine.get_current_state_id() == StateId::Plugged);
    machine.feed(Event{StateDeadlineEvt{}});
    CHECK(machine.get_current_state_id() == StateId::SlacMatching);
    CHECK(fx.mocks.slac.records == std::vector<std::string>{"reset()", "trigger_matching()"});
}

TEST_CASE("EvController restarts after a charger stop on an eligible pilot", "[evctl][start-rules][restart]") {
    const auto [mode, wake] =
        GENERATE(std::pair{api::ChargeMode::DcIso2, 5.0f}, std::pair{api::ChargeMode::DcIso2, 50.0f},
                 std::pair{api::ChargeMode::AcIso2, 5.0f}, std::pair{api::ChargeMode::AcIso2, 50.0f});
    TestFixture fx;
    auto ctx = fx.make_ctx();
    if (mode == api::ChargeMode::DcIso2) {
        ctx->pending_car = merge_patch(ctx->pending_car, car_patch("ISO15118_2", "DC"));
    } else {
        ctx->pending_car = merge_patch(ctx->pending_car, car_patch("ISO15118_2", "AC"));
    }
    set_mode(*ctx, mode);
    fsm::v2::FSM<StateBase> machine{std::make_unique<Charging>(*ctx)};
    fx.mocks.slac.clear();

    stop_and_finish(fx, machine, Event{IsoStopFromChargerEvt{}});
    machine.feed(pwm(100.0f));
    machine.feed(Event{StateDeadlineEvt{}});
    machine.feed(pwm(100.0f));
    CHECK(machine.get_current_state_id() == StateId::Plugged);
    machine.feed(pwm(wake));
    if (mode == api::ChargeMode::DcIso2 && wake == 50.0f) {
        REQUIRE(machine.get_current_state_id() == StateId::Plugged);
        CHECK(fx.timer.state_timer_arms.back() == std::chrono::seconds{10});
        machine.feed(pwm(5.0f));
    }
    CHECK(machine.get_current_state_id() == StateId::SlacMatching);
    CHECK(fx.mocks.slac.records == std::vector<std::string>{"reset()", "trigger_matching()"});
}

TEST_CASE("EvController retains the car snapshot across a charger restart", "[evctl][start-rules][restart]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->pending_car = merge_patch(ctx->pending_car, car_patch("ISO15118_2", "DC"));
    ctx->activate_car();
    set_mode(*ctx, api::ChargeMode::DcIso2);
    fsm::v2::FSM<StateBase> machine{std::make_unique<Charging>(*ctx)};
    fx.mocks.slac.clear();
    machine.feed(Event{IsoStopFromChargerEvt{}});
    ctx->pending_car = merge_patch(
        ctx->pending_car,
        api::CarProfilePatch{{{"protocols", {"IEC61851"}},
                              {"services", {"AC"}},
                              {"ac", {{"max_current_a", 16.0}, {"charging_current_a", 16.0}, {"phases", 3}}}}});
    machine.feed(Event{IsoV2GFinishedEvt{}});
    REQUIRE(machine.get_current_state_id() == StateId::Plugged);
    drain_enqueued(fx, machine);
    REQUIRE(ctx->car().protocols.front() == api::CarProtocol::ISO15118_2);
    machine.feed(Event{StateDeadlineEvt{}});
    machine.feed(pwm(5.0f));
    CHECK(machine.get_current_state_id() == StateId::SlacMatching);
    CHECK(contains_substr(fx.mocks.slac.records, "trigger_matching()"));
}

TEST_CASE("EvController stop_session ends the wait after a charger stop", "[evctl][start-rules][restart]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->pending_car = merge_patch(ctx->pending_car, car_patch("ISO15118_2", "DC"));
    set_mode(*ctx, api::ChargeMode::DcIso2);
    fsm::v2::FSM<StateBase> machine{std::make_unique<Charging>(*ctx)};
    stop_and_finish(fx, machine, Event{IsoStopFromChargerEvt{}});
    machine.feed(Event{StateDeadlineEvt{}});
    fx.mocks.iso.records.clear();

    machine.feed(Event{StopSessionCmd{}});

    CHECK(machine.get_current_state_id() == StateId::Done);
    REQUIRE_FALSE(fx.mocks.iso.records.empty());
    CHECK(fx.mocks.iso.records.front() == "stop_charging()");
    CHECK_FALSE(ctx->vars.session);
    machine.feed(pwm(5.0f));
    CHECK(machine.get_current_state_id() == StateId::Done);
}

TEST_CASE("EvController waits in Plugged after a charger stop with no wake-up", "[evctl][start-rules][restart]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->pending_car = merge_patch(ctx->pending_car, car_patch("ISO15118_2", "DC"));
    set_mode(*ctx, api::ChargeMode::DcIso2);
    fsm::v2::FSM<StateBase> machine{std::make_unique<Charging>(*ctx)};
    fx.mocks.slac.clear();

    stop_and_finish(fx, machine, Event{IsoStopFromChargerEvt{}});
    machine.feed(pwm(50.0f));
    machine.feed(pwm(100.0f));
    fx.timer.state_timer_arms.clear();
    machine.feed(Event{StateDeadlineEvt{}});
    for (int i = 0; i < 20; ++i) {
        machine.feed(pwm(100.0f));
    }
    machine.feed(Event{StateDeadlineEvt{}});
    CHECK(fx.timer.state_timer_arms.empty());

    CHECK(machine.get_current_state_id() == StateId::Plugged);
    CHECK_FALSE(contains_substr(fx.mocks.slac.records, "trigger_matching()"));
    CHECK_FALSE(ctx->vars.last_fault);
}

TEST_CASE("EvController stays held after an EV stop despite 5 percent PWM", "[evctl][start-rules][restart]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->pending_car = merge_patch(ctx->pending_car, car_patch("ISO15118_2", "DC"));
    set_mode(*ctx, api::ChargeMode::DcIso2);
    fsm::v2::FSM<StateBase> machine{std::make_unique<Charging>(*ctx)};
    fx.mocks.slac.clear();

    ctx->vars.iso_session_active = true;
    stop_and_finish(fx, machine, Event{StopSessionCmd{}});

    CHECK_FALSE(ctx->vars.session);
    machine.feed(pwm(5.0f));
    CHECK(machine.get_current_state_id() == StateId::Done);
    CHECK(fx.mocks.slac.records.empty());
}

TEST_CASE("EvController pilot MCS wakes before matching", "[evctl][start-rules]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    auto session = car_patch("ISO15118_20", "MCS");
    session.edits["inlet"] = "MCS";
    ctx->pending_car = merge_patch(ctx->pending_car, session);
    std::vector<std::string> calls;
    ctx->peer_actions.slac.reset = [&] {
        fx.mocks.slac.call_reset();
        calls.push_back("reset");
    };
    ctx->peer_actions.bsp.set_cp = [&](auto cp) {
        fx.mocks.bsp.call_set_cp_state(cp);
        calls.push_back(types::ev_board_support::ev_cp_state_to_string(cp));
    };
    ctx->peer_actions.slac.trigger_matching = [&] {
        calls.push_back("trigger_matching");
        return fx.mocks.slac.call_trigger_matching();
    };
    fsm::v2::FSM<StateBase> machine{std::make_unique<Unplugged>(*ctx)};
    machine.feed(Event{BspEventPayload{types::board_support_common::BspEvent{types::board_support_common::Event::A}}});
    machine.feed(fx.timer.enqueued_events.back());
    machine.feed(pwm(5));
    REQUIRE(machine.get_current_state_id() == StateId::SlacMatching);
    CHECK(calls == std::vector<std::string>{"A", "reset", "B", "C"});
    REQUIRE(fx.timer.state_timer_arms == std::vector<std::chrono::milliseconds>{std::chrono::seconds(4)});
    machine.feed(Event{SlacStatePayload{"MATCHED"}});
    REQUIRE(machine.get_current_state_id() == StateId::SlacMatching);
    machine.feed(Event{StateDeadlineEvt{}});
    CHECK(calls == std::vector<std::string>{"A", "reset", "B", "C", "B", "trigger_matching"});
    CHECK(machine.get_current_state_id() == StateId::SlacMatching);
    CHECK(fx.timer.state_timer_arms.back() == std::chrono::seconds(20));
}

namespace module {
static EvController* test_module;
// NOLINTNEXTLINE(performance-unnecessary-value-param): signature fixed by ev-cli's generated ld-ev.hpp
void LdEverest::init(ModuleConfigs, const ModuleInfo&) {
    test_module->init();
}
void LdEverest::ready() {
    test_module->ready();
}
} // namespace module

namespace {
struct ModuleObservations {
    MockBoardSupport board;
    std::vector<Everest::error::Error> errors;
    std::map<std::string, nlohmann::json> publications;
    std::vector<std::string> states;
};

struct Adapter : module::stub::QuietModuleAdapterStub {
    everest::lib::util::monitor<ModuleObservations> observed;
    std::map<std::string, StringHandler> commands;
    std::map<std::string, ValueCallback> peers;
    void subscribe_fn(const Requirement&, const std::string& name, ValueCallback callback) override {
        peers[name] = std::move(callback);
    }
    std::shared_ptr<Everest::error::ErrorTypeMap> error_types = std::make_shared<Everest::error::ErrorTypeMap>();
    std::shared_ptr<Everest::error::ErrorDatabaseMap> errors = std::make_shared<Everest::error::ErrorDatabaseMap>();
    Adapter() {
        error_types->load_error_types_map({{"generic/CommunicationFault", "Communication lost"}});
    }
    std::shared_ptr<Everest::error::ErrorManagerImpl> get_error_manager_impl_fn(const std::string&) override {
        return std::make_shared<Everest::error::ErrorManagerImpl>(
            error_types, errors, std::list<Everest::error::ErrorType>{"generic/CommunicationFault"},
            [this](const auto& error) {
                observed.handle()->errors.push_back(error);
                observed.notify_all();
            },
            [](const auto&) {});
    }
    std::shared_ptr<Everest::error::ErrorStateMonitor> get_error_state_monitor_impl_fn(const std::string&) override {
        return std::make_shared<Everest::error::ErrorStateMonitor>(errors);
    }
    std::shared_ptr<Everest::error::ErrorFactory> get_error_factory_fn(const std::string&) override {
        return std::make_shared<Everest::error::ErrorFactory>(error_types, ImplementationIdentifier{"test_car", "main"},
                                                              Everest::error::Severity::High);
    }
    Result call_fn(const Requirement&, const std::string& name, Parameters params) override {
        if (name == "set_ac_max_current") {
            observed.handle()->board.call_set_ac_max_current(params.at("current"));
            observed.notify_all();
        }
        return {};
    }
    void ext_mqtt_publish_fn(const std::string& topic, const std::string& payload) override {
        {
            auto out = observed.handle();
            auto& publication = out->publications[topic];
            publication = nlohmann::json::parse(payload);
            if (topic == "everest_api/1/ev_controller/test_car/e2m/state") {
                out->states.push_back(publication.at("state").get<std::string>());
            }
        }
        observed.notify_all();
    }
    Everest::UnsubscribeToken ext_mqtt_subscribe_fn(const std::string& topic, StringHandler callback) override {
        commands[topic] = std::move(callback);
        return [this, topic] { commands.erase(topic); };
    }
};

struct ModuleFixture {
    TestFixture fx;
    Adapter adapter;
    Everest::MqttProvider mqtt{adapter};
    module::main::Conf impl_config;
    Everest::PtrContainer<EvController> ptr;
    // The module keeps a reference to it.
    ModuleInfo info;
    std::unique_ptr<EvController> mod;
    void init(bool with_inlet = false) {
        info.id = "test_car";
        std::vector<std::unique_ptr<connector_lockIntf>> inlet;
        if (with_inlet) {
            inlet.push_back(
                std::make_unique<connector_lockIntf>(&adapter, Requirement{"inlet_lock", 0}, "driver", std::nullopt));
        }
        mod = std::make_unique<EvController>(
            info, mqtt, std::make_unique<module::main::ev_managerImpl>(&adapter, ptr, impl_config), std::move(inlet),
            std::make_unique<ev_board_supportIntf>(&adapter, Requirement{"ev_board_support", 0}, "board", std::nullopt),
            std::vector<std::unique_ptr<ev_slacIntf>>{}, fx.cfg);
        ptr.set(mod.get());
        adapter.gather_cmds(*mod->p_main);
        module::test_module = mod.get();
        module::LdEverest::init({}, info);
    }
    void ready() {
        module::test_module = mod.get();
        module::LdEverest::ready();
    }
    void command(const std::string& name, const std::string& payload = "") {
        adapter.commands.at("everest_api/1/ev_controller/test_car/m2e/" + name)(payload);
    }
    bool wait_for_draw(const std::string& record) {
        adapter.peers.at("bsp_measurement")(
            nlohmann::json{{"cp_pwm_duty_cycle", 50}, {"proximity_pilot", {{"ampacity", "None"}}}});
        adapter.peers.at("bsp_event")(nlohmann::json{{"event", "PowerOn"}});
        auto out = adapter.observed.handle();
        return out.wait_for([&] { return contains_substr(out->board.records, record); }, std::chrono::seconds(2));
    }
};
} // namespace

TEST_CASE("EvController default session is parsed at init and used by BeginSession", "[evctl][start-rules]") {
    ModuleFixture f;
    f.fx.profile["ac"]["charging_current_a"] = 12;
    f.fx.cfg.car = f.fx.profile.dump();
    f.init();
    CHECK(f.adapter.observed.handle()->errors.empty());
    CHECK(f.adapter.observed.handle()->board.records.empty());
    f.fx.cfg.car = "invalid after init";
    f.ready();
    f.command("enable", "true");
    f.adapter.peers.at("bsp_event")(nlohmann::json{{"event", "A"}});
    REQUIRE(f.wait_for_draw("set_ac_max_current(current=12)"));
    f.mod.reset();
    CHECK(f.adapter.observed.handle()->errors.empty());
}

TEST_CASE("invalid installation car fails at startup", "[evctl][start-rules]") {
    ModuleFixture f;
    f.fx.cfg.car = GENERATE(std::string{"{"}, std::string{R"({"mode":"unknown"})"});
    REQUIRE_THROWS(f.init());
}

TEST_CASE("EvController configured session overrides the default session", "[evctl][start-rules]") {
    ModuleFixture f;
    f.fx.profile["ac"]["charging_current_a"] = 12;
    f.fx.cfg.car = f.fx.profile.dump();
    f.init();
    f.ready();
    f.command("patch_car", R"({"ac":{"charging_current_a":9}})");
    f.command("enable", "true");
    f.adapter.peers.at("bsp_event")(nlohmann::json{{"event", "A"}});
    REQUIRE(f.wait_for_draw("set_ac_max_current(current=9)"));
    f.mod.reset();
}

TEST_CASE("EvController subscribes only to car commands", "[evctl][world-commands]") {
    ModuleFixture f;
    f.init();
    f.ready();
    const std::string base = "everest_api/1/ev_controller/test_car/m2e/";
    for (const auto verb : {"plug", "unplug", "set_soc", "inject_fault", "clear_fault"}) {
        INFO(verb);
        CHECK_FALSE(f.adapter.commands.count(base + verb));
    }
    for (const auto verb :
         {"reset_car", "set_behaviors", "patch_car", "stop_session", "pause_session", "resume_session", "query_state",
          "bcb_toggle", "raise_error", "clear_error", "force_unlock"}) {
        INFO(verb);
        CHECK(f.adapter.commands.count(base + verb) == 1);
    }
}

TEST_CASE("force_unlock_accepts_only_an_empty_payload", "[evctl][start-rules][inlet_lock]") {
    ModuleFixture f;
    f.init();
    f.ready();
    const auto ack_after = [&](const std::string& payload) {
        const std::string topic = "everest_api/1/ev_controller/test_car/e2m/command_ack";
        f.adapter.observed.handle()->publications.erase(topic);
        f.command("force_unlock", payload);
        auto out = f.adapter.observed.handle();
        REQUIRE(out.wait_for([&] { return out->publications.count(topic) == 1; }, std::chrono::seconds(2)));
        return out->publications.at(topic);
    };
    CHECK(ack_after(R"({"connector_id":1})").at("reason") == "bad force_unlock payload");
    CHECK(ack_after("[]").at("status") == "Rejected");
    CHECK(ack_after("{}").at("reason") == "no inlet actuator");
    CHECK(ack_after("").at("reason") == "no inlet actuator");
}

TEST_CASE("startup_already_plugged_uses_pending_car_without_edge",
          "[evctl][start-rules][state_machine_startup_and_plug]") {
    ModuleFixture f;
    f.fx.cfg.enabled_at_startup = true;
    f.init();
    const bool configure = GENERATE(false, true);
    if (configure)
        f.command("patch_car", R"({"ac":{"charging_current_a":13}})");
    f.adapter.peers.at("bsp_event")(nlohmann::json{{"event", "A"}});
    f.ready();
    REQUIRE(f.wait_for_draw(configure ? "set_ac_max_current(current=13)" : "set_ac_max_current(current=16)"));
    f.mod.reset();
    auto out = f.adapter.observed.handle();
    CHECK(out->states.at(0) == "Disabled");
    CHECK(out->states.at(1) == "Plugged");
}

TEST_CASE("EvController loop abort stops the heartbeat", "[evctl][heartbeat]") {
    ModuleFixture f;
    f.fx.cfg.cfg_heartbeat_interval_ms = 5;
    f.init();
    f.ready();
    const std::string topic = "everest_api/1/ev_controller/test_car/e2m/heartbeat";
    {
        auto out = f.adapter.observed.handle();
        REQUIRE(out.wait_for([&] { return out->publications.count(topic) == 1; }, std::chrono::seconds(2)));
    }
    f.mod->on_loop_abort("injected");
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const auto after_abort = f.adapter.observed.handle()->publications.at(topic);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(f.adapter.observed.handle()->publications.at(topic) == after_abort);
}

TEST_CASE("EvController DER pilot start selects the requested annex", "[evctl][der]") {
    const auto sae = GENERATE(false, true);
    TestFixture fx;
    auto ctx = fx.make_ctx();
    auto params = car_patch("ISO15118_20", sae ? "AC_DER_SAE" : "AC_DER_IEC");
    params.edits["ac"]["max_current_a"] = params.edits["ac"]["charging_current_a"] = 12;
    params.edits["ac"]["phases"] = 1;
    params.edits["payment"] = {"EIM"};
    params.edits["session"]["departure_time_s"] = 3600;
    params.edits["session"]["e_amount_wh"] = 22000;
    ctx->patch_car(params);
    fsm::v2::FSM<StateBase> machine{std::make_unique<Unplugged>(*ctx)};
    machine.feed(pilot_input(::types::board_support_common::Event::A));
    machine.feed(fx.timer.enqueued_events.back());
    CHECK(ctx->vars.charging_current_a == 12);
    CHECK_FALSE(ctx->vars.three_phases);
    machine.feed(pwm(5));
    REQUIRE(machine.get_current_state_id() == StateId::SlacMatching);
    machine.feed(Event{SlacStatePayload{"MATCHED"}});
    REQUIRE(machine.get_current_state_id() == StateId::V2GNegotiating);
    CHECK(contains_substr(fx.mocks.iso.records,
                          sae ? "start_charging(mode=AC_DER_SAE," : "start_charging(mode=AC_DER_IEC,"));
    CHECK(contains_substr(fx.mocks.iso.records, "departure_time=3600,e_amount=22000)"));
    machine.feed(Event{IsoNegotiationEvt{api::Selected{api::CarProtocol::ISO15118_20,
                                                       sae ? api::CarService::AC_DER_SAE : api::CarService::AC_DER_IEC,
                                                       api::CarPayment::EIM}}});
    machine.feed(Event{IsoNegotiationEvt{IsoMilestone::PowerReady}});
    machine.feed(Event{IsoNegotiationEvt{IsoMilestone::PowerDeliveryStartSent}});
    CHECK(machine.get_current_state_id() == StateId::Charging);
    machine.feed(pilot_input(::types::board_support_common::Event::PowerOn));
    ctx->update_power_flow();
    CHECK(contains_substr(fx.mocks.bsp.records, "set_ac_max_current(current=12)"));
}

TEST_CASE("EvController rejected DER start publishes the internal diagnostic", "[evctl][der]") {
    TestFixture fx;
    fx.mocks.iso.next_start_charging_result = false;
    auto ctx = fx.make_ctx();
    auto params = car_patch("ISO15118_20", "AC_DER_SAE");
    ctx->patch_car(params);
    fsm::v2::FSM<StateBase> machine{std::make_unique<Unplugged>(*ctx)};
    machine.feed(pilot_input(::types::board_support_common::Event::A));
    machine.feed(fx.timer.enqueued_events.back());
    machine.feed(pwm(5));
    machine.feed(Event{SlacStatePayload{"MATCHED"}});
    REQUIRE(kind_of(fx.timer.enqueued_events.back()) == EventKind::InternalFault);
    const auto fault = std::get<InternalFault>(fx.timer.enqueued_events.back().payload);
    CHECK(fault.type == api::FaultType::Internal);
    CHECK(fault.message == "iso_start_charging rejected");
    machine.feed(fx.timer.enqueued_events.back());
    REQUIRE(machine.get_current_state_id() == StateId::Faulted);
    const auto report = api::deserialize<api::FaultReport>(payload_for(fx.sink, fx.topics.everest_to_extern("fault")));
    CHECK(report.type == api::FaultType::Internal);
    CHECK(report.message == "iso_start_charging rejected");
}

TEST_CASE("EvController DER publications convert every ISO flavor", "[evctl][der]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    using IsoFlavor = ::types::iso15118::DerFlavor;
    for (const auto& [input, expected] : {std::pair{IsoFlavor::AC_DER_IEC, api::DerFlavor::IEC},
                                          std::pair{IsoFlavor::AC_DER_SAE, api::DerFlavor::SAE}}) {
        fx.sink.clear();
        ::types::iso15118::DerNegotiatedFunctions negotiated{};
        negotiated.flavor = input;
        ctx->publish_e2m_der_negotiated_functions(negotiated);
        CHECK(api::deserialize<api::DerNegotiatedFunctions>(
                  payload_for(fx.sink, fx.topics.everest_to_extern("der_negotiated_functions")))
                  .flavor == expected);
        ::types::iso15118::DerControlReceived control{};
        control.flavor = input;
        ctx->publish_e2m_der_control(control);
        CHECK(api::deserialize<api::DerControl>(payload_for(fx.sink, fx.topics.everest_to_extern("der_control")))
                  .flavor == expected);
    }
    ::types::iso15118::DerNegotiatedFunctions invalid{};
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange): deliberately invalid value to test rejection
    invalid.flavor = static_cast<IsoFlavor>(-1);
    CHECK_THROWS_AS(ctx->publish_e2m_der_negotiated_functions(invalid), std::out_of_range);
}

TEST_CASE("EvController DER publications convert every ISO control source", "[evctl][der]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    using IsoSource = ::types::iso15118::DerControlSource;
    for (const auto& [input, expected] :
         {std::pair{IsoSource::ChargeParameterDiscovery, api::DerControlSource::ChargeParameterDiscovery},
          std::pair{IsoSource::ChargeLoop, api::DerControlSource::ChargeLoop}}) {
        fx.sink.clear();
        ::types::iso15118::DerControlReceived control{};
        control.source = input;
        ctx->publish_e2m_der_control(control);
        CHECK(api::deserialize<api::DerControl>(payload_for(fx.sink, fx.topics.everest_to_extern("der_control")))
                  .source == expected);
    }
    ::types::iso15118::DerControlReceived invalid{};
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange): deliberately invalid value to test rejection
    invalid.source = static_cast<IsoSource>(-1);
    CHECK_THROWS_AS(ctx->publish_e2m_der_control(invalid), std::out_of_range);
}

TEST_CASE("Ready publishes logical inlet confirmation without a provider", "[evctl][inlet]") {
    ModuleFixture f;
    f.init();
    f.ready();
    const std::string topic = "everest_api/1/ev_controller/test_car/e2m/inlet_lock";
    auto out = f.adapter.observed.handle();
    REQUIRE(out.wait_for([&] { return out->publications.count(topic) != 0; }, std::chrono::seconds(1)));
    CHECK(out->publications.at(topic).at("confirmation") == "bypassed");
}

TEST_CASE("EvController subscribes to inlet feedback before ready", "[evctl][inlet]") {
    ModuleFixture f;
    f.init(true);
    REQUIRE(f.adapter.peers.count("lock_state") == 1);
    f.adapter.peers.at("lock_state")("Unlocked");
    f.ready();
    const std::string topic = "everest_api/1/ev_controller/test_car/e2m/inlet_lock";
    auto observations = f.adapter.observed.handle();
    REQUIRE(observations.wait_for(
        [&] {
            const auto it = observations->publications.find(topic);
            return it != observations->publications.end() && it->second.at("state") == "Unlocked";
        },
        std::chrono::seconds(2)));
    CHECK(observations->publications.at(topic).at("bypassed") == false);
}

TEST_CASE("A physical disconnect unlocks the inlet on the main loop", "[evctl][inlet]") {
    TestFixture f;
    auto ctx = f.make_ctx();
    ctx->pilot_present = true;
    std::vector<InletLock::Command> commands;
    ctx->inlet_lock = InletLock(std::chrono::milliseconds(0), [&](auto command) { commands.push_back(command); });
    ctx->inlet_lock.decide(InletLock::Hook::Plug, InletLock::Policy::LockOnPlug);
    REQUIRE(ctx->inlet_lock.power_permitted());
    fsm::v2::FSM<StateBase> machine{std::make_unique<Plugged>(*ctx)};
    machine.feed(pilot_input(::types::board_support_common::Event::Disconnected));
    CHECK(commands == std::vector{InletLock::Command::Lock, InletLock::Command::Unlock});
    CHECK(ctx->inlet_lock.state() == InletLock::State::Unlocking);
}
