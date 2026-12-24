// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "SerializationTestHelpers.hpp"
#include "everest_api_types/ev_controller/API.hpp"
#include "everest_api_types/ev_controller/codec.hpp"
#include "nlohmann/json.hpp"
#include "value_of.hpp"
#include <gtest/gtest.h>
#include <stdexcept>
#include <string>
#include <variant>

using namespace everest::lib::API::V1_0::types::ev_controller;

namespace {

ChargingCurve make_valid_curve(bool loop) {
    ChargingCurve curve;
    curve.loop = loop;

    CurvePoint p0;
    p0.t_offset_ms = 0;
    p0.current_a = 6.0f;
    p0.three_phases = false;
    p0.ramp_ms.reset();
    curve.points.push_back(p0);

    CurvePoint p1;
    p1.t_offset_ms = 1000;
    p1.current_a = 16.0f;
    p1.three_phases = true;
    p1.ramp_ms.emplace(500);
    curve.points.push_back(p1);

    CurvePoint p2;
    p2.t_offset_ms = 5000;
    p2.current_a = 32.0f;
    p2.three_phases = true;
    p2.ramp_ms.emplace(2000);
    curve.points.push_back(p2);

    return curve;
}

void expect_curve_eq(ChargingCurve const& a, ChargingCurve const& b) {
    EXPECT_EQ(a.loop, b.loop);
    ASSERT_EQ(a.points.size(), b.points.size());
    for (size_t i = 0; i < a.points.size(); ++i) {
        SCOPED_TRACE("point index " + std::to_string(i));
        EXPECT_EQ(a.points[i].t_offset_ms, b.points[i].t_offset_ms);
        EXPECT_FLOAT_EQ(a.points[i].current_a, b.points[i].current_a);
        EXPECT_EQ(a.points[i].three_phases, b.points[i].three_phases);
        expect_opt_eq(a.points[i].ramp_ms, b.points[i].ramp_ms);
    }
}

} // namespace

TEST(ev_controller, ChargingCurve_roundtrip_loop_true) {
    auto original = make_valid_curve(true);
    auto ser = serialize(original);
    auto des = deserialize<ChargingCurve>(ser);
    expect_curve_eq(original, des);
}

TEST(ev_controller, ChargingCurve_roundtrip_loop_false) {
    auto original = make_valid_curve(false);
    auto ser = serialize(original);
    auto des = deserialize<ChargingCurve>(ser);
    expect_curve_eq(original, des);
}

TEST(ev_controller, ChargingCurve_empty_points_rejected) {
    auto bad = R"({"points":[],"loop":false})";
    EXPECT_THROW(deserialize<ChargingCurve>(bad), std::out_of_range);
}

TEST(ev_controller, ChargingCurve_non_monotonic_t_offset_rejected) {
    auto equal_offsets = R"({
        "points":[
            {"t_offset_ms":0,"current_a":6.0,"three_phases":false},
            {"t_offset_ms":1000,"current_a":16.0,"three_phases":true},
            {"t_offset_ms":1000,"current_a":24.0,"three_phases":true}
        ],
        "loop":false
    })";
    EXPECT_THROW(deserialize<ChargingCurve>(equal_offsets), std::out_of_range);

    auto decreasing_offsets = R"({
        "points":[
            {"t_offset_ms":0,"current_a":6.0,"three_phases":false},
            {"t_offset_ms":2000,"current_a":16.0,"three_phases":true},
            {"t_offset_ms":1500,"current_a":24.0,"three_phases":true}
        ],
        "loop":false
    })";
    EXPECT_THROW(deserialize<ChargingCurve>(decreasing_offsets), std::out_of_range);
}

TEST(ev_controller, ChargerFault_roundtrip) {
    const auto wire = R"({"state":"Faulted","substate":"ChargerFault"})";
    const auto state = deserialize<StateReport>(wire);
    EXPECT_EQ(state.substate, Substate::ChargerFault);
    EXPECT_EQ(nlohmann::json::parse(serialize(state)), nlohmann::json::parse(wire));
}

TEST(ev_controller, FaultType_ChargerFault_roundtrip) {
    const auto type = deserialize<FaultType>(R"("ChargerFault")");
    EXPECT_EQ(type, FaultType::ChargerFault);
    EXPECT_EQ(serialize(type), R"("ChargerFault")");
}

TEST(ev_controller, FaultType_rejects_world_faults) {
    for (const auto* name : {"DiodeFail", "RcdError", "CpErrorE"}) {
        EXPECT_THROW(deserialize<FaultType>(nlohmann::json(name).dump()), std::out_of_range);
    }
}

TEST(ev_controller, FaultType_has_no_SlacTimeout) {
    EXPECT_THROW(deserialize<FaultType>(R"("SlacTimeout")"), std::out_of_range);
}

TEST(ev_controller, software_FaultReport_preserves_wire_fields) {
    const FaultReport report{FaultType::Internal, "no ev_slac peer", std::nullopt};
    const auto wire = serialize(report);
    EXPECT_EQ(nlohmann::json::parse(wire), (nlohmann::json{{"type", "Internal"}, {"message", "no ev_slac peer"}}));
    const auto decoded = deserialize<FaultReport>(wire);
    EXPECT_EQ(decoded.type, report.type);
    EXPECT_EQ(decoded.message, report.message);
    EXPECT_FALSE(decoded.rcd_mA);
}

TEST(ev_controller, DerNegotiatedFunctions_roundtrip) {
    for (const auto* flavor : {"IEC", "SAE"}) {
        for (const auto& functions : {nlohmann::json::array(), nlohmann::json{"one", "two"}}) {
            const nlohmann::json wire{{"flavor", flavor}, {"functions", functions}};
            EXPECT_EQ(nlohmann::json::parse(serialize(deserialize<DerNegotiatedFunctions>(wire.dump()))), wire);
        }
    }
}

TEST(ev_controller, DerControl_roundtrip_preserves_optional_fields) {
    const std::vector<nlohmann::json> cases{
        {{"flavor", "IEC"}, {"source", "ChargeParameterDiscovery"}},
        {{"flavor", "IEC"},
         {"source", "ChargeLoop"},
         {"dso_q_setpoint", -1234.56789f},
         {"dso_cos_phi_setpoint", 0.95f}},
        {{"flavor", "SAE"},
         {"source", "ChargeParameterDiscovery"},
         {"permit_service", true},
         {"enabled_functions", {"one", "two"}}},
        {{"flavor", "SAE"},
         {"source", "ChargeLoop"},
         {"permit_service", false},
         {"enabled_functions", nlohmann::json::array()},
         {"problems", {"bad curve"}}},
    };
    for (const auto& wire : cases) {
        EXPECT_EQ(nlohmann::json::parse(serialize(deserialize<DerControl>(wire.dump()))), wire);
    }
}

TEST(ev_controller, numbers_need_numbers_of_their_type) {
    EXPECT_TRUE(try_deserialize<SetChargingCurrentParams>(R"({"current_a": 16, "three_phases": true, "ramp_ms": 5})"));
    EXPECT_FALSE(try_deserialize<SetChargingCurrentParams>(R"({"current_a": false, "three_phases": true})"));
    EXPECT_FALSE(
        try_deserialize<SetChargingCurrentParams>(R"({"current_a": 16, "three_phases": true, "ramp_ms": 1.5})"));
    EXPECT_FALSE(try_deserialize<BcbToggleParams>(R"({"count": true})"));
    EXPECT_FALSE(try_deserialize<CurvePoint>(R"({"t_offset_ms": 0.5, "current_a": 6, "three_phases": false})"));
    EXPECT_FALSE(try_deserialize<BptParams>(R"({"discharge_max_current_limit": 1, "discharge_max_power_limit": 1,
        "discharge_target_current": 1, "discharge_minimal_soc": "20"})"));
    EXPECT_FALSE(try_deserialize<SetPresentValuesParams>(R"({"present_voltage": true})"));
    EXPECT_FALSE(try_deserialize<SetPresentValuesParams>(R"({"present_active_power": "1"})"));
    EXPECT_FALSE(try_deserialize<DerControl>(R"({"flavor": "IEC", "source": "ChargeLoop", "dso_q_setpoint": true})"));
    EXPECT_FALSE(try_deserialize<EvInfo>(R"({"soc_pct": 1, "battery_capacity_wh": 1, "battery_charge_wh": 1,
        "target_current_a": 1, "target_voltage_v": false})"));
    EXPECT_TRUE(try_deserialize<IsoSessionEvent>(R"({"kind": "DcPowerOn", "dc_voltage_v": 400})"));
    EXPECT_FALSE(try_deserialize<IsoSessionEvent>(R"({"kind": "DcPowerOn", "dc_voltage_v": "400"})"));
    EXPECT_TRUE(try_deserialize<FaultReport>(R"({"type": "Internal", "rcd_mA": 30})"));
    EXPECT_FALSE(try_deserialize<FaultReport>(R"({"type": "Internal", "rcd_mA": true})"));
}

TEST(ev_controller, EvInfo_carries_the_power_flow) {
    const auto info = deserialize<EvInfo>(R"({"soc_pct": 30, "battery_capacity_wh": 60000, "battery_charge_wh": 18000,
        "target_current_a": 0, "target_voltage_v": 0, "power_flow": "AwaitingPower"})");
    EXPECT_EQ(info.power_flow, PowerFlow::AwaitingPower);
    EXPECT_EQ(deserialize<EvInfo>(serialize(info)).power_flow, PowerFlow::AwaitingPower);
    EXPECT_FALSE(try_deserialize<EvInfo>(R"({"soc_pct": 30, "battery_capacity_wh": 60000, "battery_charge_wh": 18000,
        "target_current_a": 0, "target_voltage_v": 0, "power_flow": "Flowing"})"));
}

TEST(ev_controller, numbers_out_of_range_are_rejected) {
    // 2^31 and 2^32 + 1 would wrap an int32_t; 1e39 would turn a float into infinity.
    EXPECT_TRUE(try_deserialize<BcbToggleParams>(R"({"count": 2147483647})"));
    EXPECT_FALSE(try_deserialize<BcbToggleParams>(R"({"count": 2147483648})"));
    EXPECT_FALSE(try_deserialize<BcbToggleParams>(R"({"count": -2147483649})"));
    EXPECT_FALSE(try_deserialize<CurvePoint>(R"({"t_offset_ms": 4294967297, "current_a": 6, "three_phases": false})"));
    EXPECT_FALSE(try_deserialize<SetChargingCurrentParams>(R"({"current_a": -1e39, "three_phases": true})"));
}

TEST(ev_controller, payload_nested_too_deep_is_rejected) {
    const auto with_nested = [](std::size_t depth) {
        return R"({"battery": {"extra": )" + std::string(depth, '[') + std::string(depth, ']') + "}}";
    };
    EXPECT_TRUE(try_deserialize<CarProfilePatch>(with_nested(8)));
    EXPECT_FALSE(try_deserialize<CarProfilePatch>(with_nested(100000)));
}

TEST(ev_controller, patch_car_patch_preserves_null_deletions) {
    using namespace everest::lib::API::V1_0::types::ev_controller;
    const auto wire = R"({"battery":{"initial_soc_pct":42.5,"soc_curve":null}})";
    const auto patch = try_deserialize<CarProfilePatch>(wire);
    ASSERT_TRUE(patch);
    EXPECT_EQ(nlohmann::json::parse(serialize(*patch)), nlohmann::json::parse(wire));
}

TEST(ev_controller, patch_car_request_id_stays_out_of_the_edits) {
    const auto wire = R"({"request_id":"r1","battery":{"initial_soc_pct":42.5}})";
    const auto patch = try_deserialize<CarProfilePatch>(wire);
    ASSERT_TRUE(patch);
    EXPECT_EQ(patch->request_id, "r1");
    EXPECT_EQ(patch->edits, nlohmann::json::parse(R"({"battery":{"initial_soc_pct":42.5}})"));
    EXPECT_EQ(nlohmann::json::parse(serialize(*patch)), nlohmann::json::parse(wire));
    EXPECT_FALSE(try_deserialize<CarProfilePatch>(R"({"request_id":7})"));
}

TEST(ev_controller, command_ack_carries_the_request_id) {
    const auto wire = R"({"command":"patch_car","status":"Accepted","request_id":"r1"})";
    const auto ack = try_deserialize<CommandAck>(wire);
    ASSERT_TRUE(ack);
    EXPECT_EQ(ack->request_id, "r1");
    EXPECT_EQ(nlohmann::json::parse(serialize(*ack)), nlohmann::json::parse(wire));
}

TEST(ev_controller, profile_patch_rejects_unknown_modes) {
    EXPECT_FALSE(try_deserialize<CarProfilePatch>(R"({"mode":"AcIec"})"));
}

TEST(ev_controller, selected_rejects_impossible_wire_tuples) {
    for (const auto* tuple : {R"({"protocol":"IEC61851","service":"AC","payment":"EIM"})",
                              R"({"protocol":"DIN70121","service":"DC","payment":"Contract"})",
                              R"({"protocol":"ISO15118_2","service":"MCS","payment":"EIM"})",
                              R"({"protocol":"ISO15118_20","service":"DC","payment":"Contract"})"}) {
        EXPECT_FALSE(try_deserialize<Selected>(tuple)) << tuple;
    }
    EXPECT_TRUE(try_deserialize<Selected>(R"({"protocol":"IEC61851","service":"AC","payment":null})"));
    EXPECT_FALSE(try_deserialize<Selected>(R"({"protocol":"IEC61851","service":"AC"})"));
}

TEST(ev_controller, state_and_substate_are_required_and_compatible) {
    EXPECT_FALSE(try_deserialize<StateReport>(R"({"state":"Charging","substate":null})"));
    EXPECT_FALSE(try_deserialize<StateReport>(R"({"state":"Plugged","substate":"SAP"})"));
    EXPECT_FALSE(try_deserialize<StateReport>(R"({"state":"Unplugged"})"));
    EXPECT_TRUE(try_deserialize<StateReport>(R"({"state":"Faulted","substate":"ChargerFault"})"));
}

TEST(ev_controller, session_curve_rejects_negative_time_or_current) {
    for (const auto* point : {R"({"t_offset_ms":-1,"current_a":8,"three_phases":true})",
                              R"({"t_offset_ms":0,"current_a":-1,"three_phases":true})",
                              R"({"t_offset_ms":0,"current_a":8,"three_phases":true,"ramp_ms":-1})"}) {
        const nlohmann::json curve{{"points", {nlohmann::json::parse(point)}}, {"loop", false}};
        EXPECT_FALSE(try_deserialize<CarSession>(nlohmann::json{{"curve", curve}}.dump()));
    }
}

TEST(ev_controller, inlet_fault_preserves_reason) {
    const auto fault = deserialize<FaultReport>(R"({"type":"InletLock","reason":"inlet_unlock_failed"})");
    EXPECT_EQ(fault.type, FaultType::InletLock);
    EXPECT_EQ(fault.reason, LockFailure::InletUnlockFailed);
    EXPECT_EQ(nlohmann::json::parse(serialize(fault)).at("reason"), "inlet_unlock_failed");
}

TEST(ev_controller, lock_fault_report_is_session_stop_unless_given) {
    const auto behaviors = R"({"inlet_lock":"lock_on_plug","slac_fallback_s":20,"ac_hlc_trigger":"nominal_or_fallback",
                              "on_pwm_off_during_iso":"hold_c","at_target":"stop"})";
    EXPECT_EQ(deserialize<BehaviorSet>(behaviors).lock_fault_report, LockFaultReport::SessionStop);
    EXPECT_EQ(nlohmann::json::parse(serialize(deserialize<BehaviorSet>(behaviors))).at("lock_fault_report"),
              "session_stop");
    const auto patched =
        merge_patch(BehaviorSet{}, deserialize<BehaviorsPatch>(R"({"lock_fault_report":"cable_check"})"));
    EXPECT_EQ(patched.lock_fault_report, LockFaultReport::CableCheck);
    EXPECT_EQ(nlohmann::json::parse(serialize(patched)).at("lock_fault_report"), "cable_check");
    EXPECT_EQ(merge_patch(patched, deserialize<BehaviorsPatch>(R"({"lock_fault_report":null})")).lock_fault_report,
              LockFaultReport::SessionStop);
    EXPECT_FALSE(try_deserialize<BehaviorsPatch>(R"({"lock_fault_report":"abort"})"));
}

TEST(ev_controller, protocol_fault_is_off_unless_given) {
    const auto behaviors = R"({"inlet_lock":"lock_on_plug","slac_fallback_s":20,"ac_hlc_trigger":"nominal_or_fallback",
                              "on_pwm_off_during_iso":"hold_c","at_target":"stop"})";
    EXPECT_EQ(deserialize<BehaviorSet>(behaviors).protocol_fault, ProtocolFault::Off);
    EXPECT_EQ(nlohmann::json::parse(serialize(deserialize<BehaviorSet>(behaviors))).at("protocol_fault"), "off");
    const auto patched =
        merge_patch(BehaviorSet{}, deserialize<BehaviorsPatch>(R"({"protocol_fault":"unoffered_energy_service"})"));
    EXPECT_EQ(patched.protocol_fault, ProtocolFault::UnofferedEnergyService);
    EXPECT_EQ(merge_patch(patched, deserialize<BehaviorsPatch>(R"({"protocol_fault":null})")).protocol_fault,
              ProtocolFault::Off);
    EXPECT_EQ(merge_patch(BehaviorSet{}, deserialize<BehaviorsPatch>(R"({"protocol_fault":"unoffered_payment"})"))
                  .protocol_fault,
              ProtocolFault::UnofferedPayment);
    EXPECT_FALSE(try_deserialize<BehaviorsPatch>(R"({"protocol_fault":"on"})"));
}
