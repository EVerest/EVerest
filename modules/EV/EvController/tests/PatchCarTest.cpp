// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "../main/EvCtlRuntime.hpp"
#include "../main/states/Disabled.hpp"
#include "TestFixture.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace module;
using namespace module::test;
namespace api = API_types::ev_controller;

TEST_CASE("patch_car_is_one_atomic_merge", "[evctl][profile]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->patch_car({{{"battery", {{"soc_curve", nullptr}}}, {"services", {"DC"}}, {"protocols", {"ISO15118_2"}}}});
    ctx->patch_car({{{"battery", {{"initial_soc_pct", 55}}}, {"ac", {{"phases", nullptr}}}}});
    const auto ack =
        api::deserialize<api::CommandAck>(last_payload_for(fx.sink, fx.topics.everest_to_extern("command_ack")));
    CHECK(ack.status == api::CommandAckStatus::Rejected);
    ctx->patch_car({});
    ctx->activate_car();
    CHECK(ctx->car().protocols == std::vector{api::CarProtocol::ISO15118_2});
    CHECK_FALSE(ctx->car().battery.soc_curve);
    CHECK(ctx->vars.soc_pct == 30);
}

TEST_CASE("patch_car_ack_echoes_the_request_id", "[evctl][profile]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    const auto ack = [&] {
        return api::deserialize<api::CommandAck>(last_payload_for(fx.sink, fx.topics.everest_to_extern("command_ack")));
    };
    ctx->patch_car({{{"battery", {{"initial_soc_pct", 42.5}}}}, "accepted-1"});
    CHECK(ack().status == api::CommandAckStatus::Accepted);
    CHECK(ack().request_id == "accepted-1");
    ctx->patch_car({{{"battery", {{"initial_soc_pct", 142.5}}}}, "rejected-2"});
    CHECK(ack().status == api::CommandAckStatus::Rejected);
    CHECK(ack().request_id == "rejected-2");
    ctx->patch_car({{{"battery", {{"initial_soc_pct", 42.5}}}}});
    CHECK_FALSE(ack().request_id.has_value());
}

TEST_CASE("patch_car_soc_then_dc_patch_preserves_42_5_pct", "[evctl][profile]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->patch_car({{{"battery", {{"initial_soc_pct", 42.5}}}}});
    ctx->patch_car(car_patch("ISO15118_2", "DC"));
    ctx->activate_car();
    CHECK(ctx->vars.soc_pct == 42.5f);
    CHECK(ctx->vars.battery_charge_wh == 25500);
    ctx->patch_car({{{"battery", {{"initial_soc_pct", 80}}}}});
    ctx->activate_car();
    CHECK(ctx->vars.soc_pct == 42.5f);
    ctx->unplug_car();
    ctx->activate_car();
    CHECK(ctx->vars.soc_pct == 80);
    ctx->unplug_car();
    ctx->activate_car();
    CHECK(ctx->vars.soc_pct == 30);
}

TEST_CASE("reset_car_drops_pending_edits", "[evctl][profile]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->set_behaviors({{{"slac_fallback_s", 4}}});
    ctx->patch_car({{{"battery", {{"initial_soc_pct", 42.5}}}}});
    ctx->reset_car();
    ctx->activate_car();
    CHECK(ctx->vars.soc_pct == 30);
    CHECK(ctx->behaviors().slac_fallback_s == 20);
    ctx->set_behaviors({{{"slac_fallback_s", 3}}});
    ctx->patch_car({{{"battery", {{"initial_soc_pct", 42.5}}}}});
    ctx->reset_car();
    CHECK(ctx->behaviors().slac_fallback_s == 3);
    ctx->unplug_car();
    ctx->activate_car();
    CHECK(ctx->vars.soc_pct == 30);
    CHECK(ctx->behaviors().slac_fallback_s == 20);
}

TEST_CASE("set_behaviors_merges_atomically", "[evctl][profile]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->patch_car({{{"behaviors", {{"inlet_lock", "none"}, {"slac_fallback_s", 9}}}}});
    ctx->set_behaviors({{{"slac_fallback_s", 0}}});
    ctx->set_behaviors({});
    for (auto invalid : {nlohmann::json{{"slac_fallback_s", -1}}, nlohmann::json{{"at_target", "unknown"}},
                         nlohmann::json{{"foreign", nullptr}}}) {
        invalid["inlet_lock"] = "lock_before_power";
        ctx->set_behaviors({invalid});
        CHECK(ctx->behaviors().inlet_lock == api::InletLockPolicy::None);
        CHECK(ctx->behaviors().slac_fallback_s == 0);
    }
    ctx->set_behaviors({{{"slac_fallback_s", nullptr}}});
    ctx->activate_car();
    CHECK(ctx->behaviors().slac_fallback_s == 20);
    CHECK(ctx->behaviors().inlet_lock == api::InletLockPolicy::None);
}

TEST_CASE("behaviors_publication_matches_effective_set", "[evctl][profile]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    const auto topic = fx.topics.everest_to_extern("behaviors");
    auto check = [&]() {
        CHECK(nlohmann::json::parse(last_payload_for(fx.sink, topic)) ==
              nlohmann::json::parse(api::serialize(ctx->behaviors())));
        fx.sink.clear();
    };
    ctx->set_behaviors({});
    check();
    ctx->activate_car();
    check();
    ctx->set_behaviors({{{"at_target", "stop"}}});
    check();
    auto fsm = std::make_unique<fsm::v2::FSM<StateBase>>(std::make_unique<Disabled>(*ctx));
    everest::lib::util::thread_safe_queue<Event> queue;
    queue.push(Event{QueryStateCmd{}});
    EvCtlRuntime::drain_step(fsm, *ctx, queue, false);
    check();
    ctx->unplug_car();
    check();
}

TEST_CASE("behavior_registry_has_one_owner_per_hook", "[evctl][profile]") {
    STATIC_REQUIRE(BehaviorBinding<BehaviorHook::SlacStart>::member == &api::BehaviorSet::slac_fallback_s);
    STATIC_REQUIRE(BehaviorBinding<BehaviorHook::BatteryTarget>::member == &api::BehaviorSet::at_target);
    STATIC_REQUIRE(BehaviorBinding<BehaviorHook::IsoPwmOff>::member == &api::BehaviorSet::on_pwm_off_during_iso);
    STATIC_REQUIRE(BehaviorBinding<BehaviorHook::AcHlcStart>::member == &api::BehaviorSet::ac_hlc_trigger);
    STATIC_REQUIRE(BehaviorBinding<BehaviorHook::InletLockDecision>::member == &api::BehaviorSet::inlet_lock);
    STATIC_REQUIRE(BehaviorBinding<BehaviorHook::IsoStart>::member == &api::BehaviorSet::protocol_fault);
    STATIC_REQUIRE(BehaviorBinding<BehaviorHook::IsoLockFaultReport>::member == &api::BehaviorSet::lock_fault_report);
    STATIC_REQUIRE_FALSE(
        std::is_assignable_v<BehaviorBinding<BehaviorHook::AcHlcStart>&, BehaviorBinding<BehaviorHook::SlacStart>>);
}

TEST_CASE("behavior_replacement_waits_for_next_hook", "[evctl][profile]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->activate_car();
    auto sample = [&] { return sample_behavior<BehaviorHook::SlacStart>(ctx->behaviors()); };
    const auto deadline = std::chrono::seconds(sample());
    ctx->arm_timer(deadline);
    ctx->set_behaviors({{{"slac_fallback_s", 7}}});
    CHECK(fx.timer.state_timer_arms == std::vector<std::chrono::milliseconds>{std::chrono::seconds(20)});
    CHECK(sample() == 7);
    CHECK(ctx->car().behaviors.slac_fallback_s == 20);
}

TEST_CASE("installation_car_requires_valid_capabilities", "[evctl][profile]") {
    TestFixture fx;
    for (const auto& edit :
         {R"({"protocols":["DIN70121"],"services":["AC"]})", R"({"protocols":["ISO15118_2","ISO15118_2"]})",
          R"({"ac":{"nominal_voltage":260}})", R"({"ac":{"phases":2}})", R"({"ac":{"charging_current_a":17}})",
          R"({"dc":{"target_voltage_v":1000}})", R"({"session":{"e_amount_wh":4294967297}})",
          R"({"battery":{"capacity_wh":0}})",
          R"({"battery":{"soc_curve":[{"soc_pct":60,"current_fraction":0.5},{"soc_pct":60,"current_fraction":0.4}]}})",
          R"({"protocol_fault":"off"})"}) {
        auto candidate = fx.profile;
        candidate.merge_patch(nlohmann::json::parse(edit));
        INFO(edit);
        CHECK_FALSE(api::try_deserialize<api::CarProfile>(candidate.dump()));
    }
}

TEST_CASE("protocol_fault_requires_an_iso15118_2_only_car", "[evctl][profile]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    const auto ack = [&] { return last_payload_for(fx.sink, fx.topics.everest_to_extern("command_ack")); };
    ctx->patch_car({{{"protocols", {"ISO15118_2", "DIN70121"}}, {"services", {"DC"}}}});
    ctx->patch_car({{{"behaviors", {{"protocol_fault", "unoffered_payment"}}}}});
    CHECK(ack().find("protocol_fault") != std::string::npos);
    ctx->set_behaviors({{{"protocol_fault", "unoffered_energy_service"}}});
    CHECK(ack().find("protocol_fault") != std::string::npos);
    CHECK(ctx->behaviors().protocol_fault == api::ProtocolFault::Off);
    ctx->patch_car(car_patch("ISO15118_2", "DC"));
    ctx->set_behaviors({{{"protocol_fault", "unoffered_energy_service"}}});
    CHECK(ctx->behaviors().protocol_fault == api::ProtocolFault::UnofferedEnergyService);
    auto configured = fx.profile;
    configured.merge_patch(
        {{"protocols", {"ISO15118_20", "ISO15118_2"}}, {"behaviors", {{"protocol_fault", "unoffered_payment"}}}});
    CHECK_FALSE(api::try_deserialize<api::CarProfile>(configured.dump()));
}

TEST_CASE("lock_fault_report_takes_session_stop_or_cable_check", "[evctl][profile]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    const auto ack = [&] {
        return api::deserialize<api::CommandAck>(last_payload_for(fx.sink, fx.topics.everest_to_extern("command_ack")));
    };
    CHECK(ctx->behaviors().lock_fault_report == api::LockFaultReport::SessionStop);
    ctx->set_behaviors({{{"lock_fault_report", "cable_check"}}});
    CHECK(ack().status == api::CommandAckStatus::Accepted);
    CHECK(ctx->behaviors().lock_fault_report == api::LockFaultReport::CableCheck);
    ctx->patch_car({{{"behaviors", {{"lock_fault_report", "abort"}}}}});
    CHECK(ack().status == api::CommandAckStatus::Rejected);
    ctx->set_behaviors({{{"lock_fault_report", "abort"}}});
    CHECK(ack().status == api::CommandAckStatus::Rejected);
    CHECK(ctx->behaviors().lock_fault_report == api::LockFaultReport::CableCheck);
}

TEST_CASE("iso_start_samples_the_lock_fault_report_behavior", "[evctl][profile]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->patch_car(car_patch("DIN70121", "DC"));
    ctx->activate_car();
    REQUIRE(ctx->iso_start_charging());
    ctx->set_behaviors({{{"lock_fault_report", "cable_check"}}});
    REQUIRE(ctx->iso_start_charging());
    REQUIRE(fx.mocks.iso.records.size() >= 2);
    CHECK(fx.mocks.iso.records.at(fx.mocks.iso.records.size() - 2).find("lock_fault_report") == std::string::npos);
    CHECK(fx.mocks.iso.records.back().find(",lock_fault_report=cable_check)") != std::string::npos);
}

TEST_CASE("iso_start_samples_the_protocol_fault_behavior", "[evctl][profile]") {
    TestFixture fx;
    auto ctx = fx.make_ctx();
    ctx->patch_car(car_patch("ISO15118_2", "DC"));
    ctx->activate_car();
    REQUIRE(ctx->iso_start_charging());
    ctx->set_behaviors({{{"protocol_fault", "unoffered_payment"}}});
    REQUIRE(ctx->iso_start_charging());
    REQUIRE(fx.mocks.iso.records.size() >= 2);
    CHECK(fx.mocks.iso.records.at(fx.mocks.iso.records.size() - 2).find("protocol_fault") == std::string::npos);
    CHECK(fx.mocks.iso.records.back().find(",protocol_fault=unoffered_payment)") != std::string::npos);
}
