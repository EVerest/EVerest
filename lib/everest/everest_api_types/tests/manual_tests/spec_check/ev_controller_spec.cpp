// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "SpecDrift.hpp"

#include <everest_api_types/ev_controller/API.hpp>
#include <everest_api_types/ev_controller/codec.hpp>
#include <everest_api_types/generic/API.hpp>
#include <everest_api_types/generic/codec.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace api = everest::lib::API::V1_0::types::ev_controller;
namespace generic = everest::lib::API::V1_0::types::generic;
using spec_drift::json;

template <class T> json round_trip(json const& payload) {
    T value{};
    if (not api::adl_deserialize(payload.dump(), value)) {
        throw std::invalid_argument("deserialization failed");
    }
    return json::parse(api::serialize(value));
}

template <class T> json generic_round_trip(json const& payload) {
    T value{};
    if (not generic::adl_deserialize(payload.dump(), value)) {
        throw std::invalid_argument("deserialization failed");
    }
    return json::parse(generic::serialize(value));
}

template <class T> json codec(T const& value) {
    return json::parse(api::serialize(value));
}

template <class E> std::vector<json> values() {
    return spec_drift::enum_values<E>([](E value) { return api::serialize(value); });
}

spec_drift::Channels channels() {
    const api::BehaviorSet behaviors{};
    const json full_patch = {{"mode", "conformant"},      {"protocols", {"ISO15118_2"}},
                             {"services", {"AC"}},        {"payment", {"EIM"}},
                             {"inlet", "Combo"},          {"battery", {{"initial_soc_pct", 42.5}}},
                             {"ac", json::object()},      {"dc", json::object()},
                             {"session", json::object()}, {"behaviors", codec(behaviors)}};
    const auto error =
        json::parse(generic::serialize(generic::Error{generic::ErrorEnum::VendorError, "sub type", "message"}));
    const std::vector<json> flags{json::parse(generic::serialize(true)), json::parse(generic::serialize(false))};

    return {
        {"m2e/enable", {generic_round_trip<bool>, flags}},
        {"m2e/patch_car", {round_trip<api::CarProfilePatch>, {codec(api::CarProfilePatch{full_patch, "patch-1"})}}},
        {"m2e/reset_car", {round_trip<api::ResetCar>, {codec(api::ResetCar{})}}},
        {"m2e/force_unlock", {round_trip<api::ForceUnlock>, {codec(api::ForceUnlock{})}}},
        {"m2e/set_behaviors", {round_trip<api::BehaviorsPatch>, {codec(api::BehaviorsPatch{codec(behaviors)})}}},
        {"e2m/behaviors", {round_trip<api::BehaviorSet>, {codec(behaviors)}}},
        {"e2m/inlet_lock",
         {round_trip<api::InletLockReport>,
          {codec(api::InletLockReport{api::LockPhase::LockFailed, api::LockFeedback::Unknown,
                                      api::LockConfirmation::Pending, false, api::LockFailure::InletLockFailed}),
           codec(api::InletLockReport{api::LockPhase::Unlocking, api::LockFeedback::Unknown,
                                      api::LockConfirmation::Pending, false, std::nullopt,
                                      api::LockRelease::Forced})}}},
        {"e2m/selected",
         {round_trip<api::Selected>,
          {codec(api::Selected{api::CarProtocol::IEC61851, api::CarService::AC, std::nullopt}),
           codec(api::Selected{api::CarProtocol::ISO15118_2, api::CarService::DC, api::CarPayment::Contract})}}},
        {"e2m/no_common_mode", {round_trip<api::NoCommonMode>, {codec(api::NoCommonMode{})}}},
        {"m2e/stop_session", {round_trip<api::StopSessionParams>, {codec(api::StopSessionParams{true})}}},
        // No codec: the module ignores the payload of a command without arguments.
        {"m2e/pause_session", {nullptr, {json::object()}}},
        {"m2e/resume_session", {nullptr, {json::object()}}},
        {"m2e/set_charging_current",
         {round_trip<api::SetChargingCurrentParams>, {codec(api::SetChargingCurrentParams{16.0F, true, 2000})}}},
        {"m2e/set_present_values",
         {round_trip<api::SetPresentValuesParams>, {codec(api::SetPresentValuesParams{400.0F, 11000.0F})}}},
        {"m2e/bcb_toggle", {round_trip<api::BcbToggleParams>, {codec(api::BcbToggleParams{3})}}},
        {"m2e/query_state", {nullptr, {json::object()}}},
        {"m2e/raise_error", {generic_round_trip<generic::Error>, {error}}},
        {"m2e/clear_error", {generic_round_trip<generic::Error>, {error}}},
        {"e2m/state",
         {round_trip<api::StateReport>, {codec(api::StateReport{api::State::Charging, api::Substate::Transfer})}}},
        {"e2m/ev_info", {round_trip<api::EvInfo>, {codec(api::EvInfo{50.0F, 60000.0F, 30000.0F, 0.0F, 0.0F})}}},
        {"e2m/bsp_event", {round_trip<api::BspEvent>, {codec(api::BspEvent{api::BspEventKind::B})}}},
        // EvController writes this payload by hand (FsmContext::publish_e2m_bsp_measurement), not with a codec.
        {"e2m/bsp_measurement", {nullptr, {json{{"cp_pwm_duty_cycle", 53.0}, {"rcd_current_mA", 5.0}}}}},
        {"e2m/slac_state", {round_trip<api::SlacState>, {codec(api::SlacState{api::SlacStateKind::Matched})}}},
        {"e2m/iso_session_event",
         {round_trip<api::IsoSessionEvent>,
          {codec(api::IsoSessionEvent{api::IsoSessionEventKind::DcPowerOn, 400.0F, 100.0F})}}},
        {"e2m/der_negotiated_functions",
         {round_trip<api::DerNegotiatedFunctions>,
          {codec(api::DerNegotiatedFunctions{api::DerFlavor::IEC, {"FixedPowerFactor"}})}}},
        {"e2m/der_control",
         {round_trip<api::DerControl>,
          {codec(api::DerControl{api::DerFlavor::SAE, api::DerControlSource::ChargeLoop, true,
                                 std::vector<std::string>{"ConstantVar"}, std::vector<std::string>{"problem"}, 1500.0F,
                                 0.5F})}}},
        {"e2m/fault",
         {round_trip<api::FaultReport>,
          {codec(api::FaultReport{api::FaultType::InletLock, "message", 30.0F, api::LockFailure::InletUnlockFailed})}}},
        {"e2m/command_ack",
         {round_trip<api::CommandAck>,
          {codec(api::CommandAck{"resume_session", api::CommandAckStatus::Rejected, "reason"}),
           codec(api::CommandAck{"patch_car", api::CommandAckStatus::Accepted, "note", "patch-1"})}}},
        {"e2m/heartbeat", {generic_round_trip<std::size_t>, {json::parse(generic::serialize(std::size_t{42}))}}},
    };
}

template <class Obj, class E> std::vector<json> field_values(std::string field, E Obj::*member) {
    return spec_drift::enum_values<E>([&](E value) {
        Obj obj{};
        obj.*member = value;
        return codec(obj).at(field).dump();
    });
}

std::vector<json> nullable(std::vector<json> values) {
    values.emplace_back(nullptr);
    return values;
}

spec_drift::Enums enums() {
    using namespace api;
    const auto lock = field_values("inlet_lock", &BehaviorSet::inlet_lock);
    const auto trigger = field_values("ac_hlc_trigger", &BehaviorSet::ac_hlc_trigger);
    const auto pwm = field_values("on_pwm_off_during_iso", &BehaviorSet::on_pwm_off_during_iso);
    const auto target = field_values("at_target", &BehaviorSet::at_target);
    const auto fault = field_values("protocol_fault", &BehaviorSet::protocol_fault);
    const auto lock_fault = field_values("lock_fault_report", &BehaviorSet::lock_fault_report);
    const auto reason = spec_drift::enum_values<LockFailure>([](auto value) {
        InletLockReport report{};
        report.reason = value;
        return codec(report).at("reason").dump();
    });
    const auto release = spec_drift::enum_values<LockRelease>([](auto value) {
        InletLockReport report{};
        report.release = value;
        return codec(report).at("release").dump();
    });
    const auto substate = spec_drift::enum_values<Substate>([](auto value) {
        return codec(StateReport{State::Charging, value}).at("substate").dump();
    });
    return {
        {"CarProfilePatch/properties/mode", nullable(field_values("mode", &CarProfile::mode))},
        {"BehaviorSet/properties/inlet_lock", lock},
        {"BehaviorsPatch/properties/inlet_lock", nullable(lock)},
        {"BehaviorSet/properties/ac_hlc_trigger", trigger},
        {"BehaviorsPatch/properties/ac_hlc_trigger", nullable(trigger)},
        {"BehaviorSet/properties/on_pwm_off_during_iso", pwm},
        {"BehaviorsPatch/properties/on_pwm_off_during_iso", nullable(pwm)},
        {"BehaviorSet/properties/at_target", target},
        {"BehaviorsPatch/properties/at_target", nullable(target)},
        {"BehaviorSet/properties/protocol_fault", fault},
        {"BehaviorsPatch/properties/protocol_fault", nullable(fault)},
        {"BehaviorSet/properties/lock_fault_report", lock_fault},
        {"BehaviorsPatch/properties/lock_fault_report", nullable(lock_fault)},
        {"Selected/properties/payment", nullable(values<CarPayment>())},
        {"NoCommonMode/properties/reason", field_values("reason", &NoCommonMode::reason)},
        {"FsmState/properties/state", field_values("state", &StateReport::state)},
        {"FsmState/properties/substate", nullable(substate)},
        {"InletLockReport/properties/state", field_values("state", &InletLockReport::state)},
        {"InletLockReport/properties/lock_state", field_values("lock_state", &InletLockReport::lock_state)},
        {"InletLockReport/properties/confirmation", field_values("confirmation", &InletLockReport::confirmation)},
        {"InletLockReport/properties/reason", reason},
        {"InletLockReport/properties/release", release},
        {"FaultReport/properties/reason", reason},
        {"CarProtocol", values<api::CarProtocol>()},
        {"CarService", values<api::CarService>()},
        {"CarPayment", values<api::CarPayment>()},
        {"BspEventKind", values<api::BspEventKind>()},
        {"SlacStateKind", values<api::SlacStateKind>()},
        {"PowerFlow", values<api::PowerFlow>()},
        {"IsoSessionEventKind", values<api::IsoSessionEventKind>()},
        {"DerFlavor", values<api::DerFlavor>()},
        {"DerControlSource", values<api::DerControlSource>()},
        {"FaultType", values<api::FaultType>()},
        {"CommandAckStatus", values<api::CommandAckStatus>()},
        {"ErrorEnum", spec_drift::enum_values<generic::ErrorEnum>(
                          [](generic::ErrorEnum value) { return generic::serialize(value); })},
    };
}

TEST(ApiSpecifications, ev_controller_spec_matches_its_codec) {
    const auto spec = std::filesystem::path{EVEREST_API_SPEC_DIR} / "ev_controller_API.yaml";
    for (auto const& error : spec_drift::check_api(spec, channels(), enums())) {
        ADD_FAILURE() << error;
    }
}

} // namespace

TEST(ApiSpecifications, ev_controller_default_car_matches_profile_example) {
    const auto specs = std::filesystem::path{EVEREST_API_SPEC_DIR};
    const auto manifest = specs / "../../../../modules/EV/EvController/manifest.yaml";
    const spec_drift::Spec api_spec(specs / "ev_controller_API.yaml");
    const spec_drift::Spec module_manifest(manifest);
    EXPECT_EQ(json::parse(module_manifest.at("/config/car/default").get<std::string>()),
              api_spec.at("/components/schemas/CarProfile/examples/0"));
}

TEST(ApiSpecifications, ev_controller_complete_profile_matches_schema) {
    spec_drift::Spec spec(std::filesystem::path{EVEREST_API_SPEC_DIR} / "ev_controller_API.yaml");
    const std::string schema = "/components/schemas/CarProfile";
    auto profile = spec.at(schema + "/examples/0");
    profile["ac"]["charging_current_a"] = 15;
    profile["session"]["curve"] = {
        {"loop", false}, {"points", {{{"t_offset_ms", 10}, {"current_a", 7}, {"three_phases", true}, {"ramp_ms", 5}}}}};
    const auto resolved = codec(api::deserialize<api::CarProfile>(profile.dump()));
    std::vector<std::string> errors;
    const auto keys = spec.validate(schema, resolved, "car", errors, true);
    EXPECT_TRUE(errors.empty()) << ::testing::PrintToString(errors);
    std::set<std::string> properties, enums, visited;
    spec.properties(schema, properties, enums, visited);
    EXPECT_EQ(spec.covered, properties);
    for (const auto& key : keys) {
        auto edited = resolved;
        edited.at(key.at.parent_pointer()).erase(key.at.back());
        EXPECT_EQ(api::try_deserialize<api::CarProfile>(edited.dump()).has_value(), !key.required)
            << key.at.to_string();
    }
}

TEST(ApiSpecifications, ev_controller_installation_options) {
    const spec_drift::Spec manifest(std::filesystem::path{EVEREST_API_SPEC_DIR} /
                                    "../../../../modules/EV/EvController/manifest.yaml");
    const auto& source = manifest.at("/config/soc_source");
    EXPECT_EQ(source.at("default"), "internal");
    EXPECT_EQ(source.at("enum"), (json::array({"internal", "external"})));
    const auto& timeout = manifest.at("/config/inlet_lock_confirmation_timeout_ms");
    EXPECT_EQ(timeout.at("minimum"), 0);
    EXPECT_EQ(timeout.at("default"), 2000);
}
