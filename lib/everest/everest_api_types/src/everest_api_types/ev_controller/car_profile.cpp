// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "ev_controller/codec.hpp"
#include "ev_controller/json_codec.hpp"
#include "utilities/json_codec_helpers.hpp"
#include <algorithm>
#include <array>
#include <set>

namespace everest::lib::API::V1_0::types::ev_controller {

namespace {
template <class E, class Names> E read_enum(const json& j, const Names& names) {
    const auto& name = j.get_ref<const std::string&>();
    const auto found = std::find(names.begin(), names.end(), name);
    if (found == names.end())
        throw std::invalid_argument("unknown value: " + name);
    return static_cast<E>(found - names.begin());
}

void require(bool valid, const char* message) {
    if (!valid)
        throw std::invalid_argument(message);
}

template <class T> void require_unique(const std::vector<T>& values, const char* key) {
    require(std::set<T>(values.begin(), values.end()).size() == values.size(), key);
}

void check_members(const json& object, std::initializer_list<std::string_view> keys) {
    if (!object.is_object())
        throw std::invalid_argument("expected an object");
    for (const auto& item : object.items()) {
        if (std::find(keys.begin(), keys.end(), item.key()) == keys.end())
            throw std::invalid_argument("unknown member: " + item.key());
    }
}
} // namespace

constexpr std::array car_protocol_names{"ISO15118_20", "ISO15118_2", "DIN70121", "IEC61851"};
void from_json(const json& j, CarProtocol& value) {
    value = read_enum<CarProtocol>(j, car_protocol_names);
}
void to_json(json& j, CarProtocol value) {
    j = car_protocol_names.at(static_cast<std::size_t>(value));
}

constexpr std::array car_service_names{"DC", "AC", "DC_BPT", "AC_BPT", "MCS", "MCS_BPT", "AC_DER_IEC", "AC_DER_SAE"};
void from_json(const json& j, CarService& value) {
    value = read_enum<CarService>(j, car_service_names);
}
void to_json(json& j, CarService value) {
    j = car_service_names.at(static_cast<std::size_t>(value));
}

constexpr std::array car_payment_names{"Contract", "EIM"};
void from_json(const json& j, CarPayment& value) {
    value = read_enum<CarPayment>(j, car_payment_names);
}
void to_json(json& j, CarPayment value) {
    j = car_payment_names.at(static_cast<std::size_t>(value));
}

constexpr std::array car_mode_names{"conformant"};
void from_json(const json& j, CarMode& value) {
    value = read_enum<CarMode>(j, car_mode_names);
}
void to_json(json& j, CarMode value) {
    j = car_mode_names.at(static_cast<std::size_t>(value));
}

constexpr std::array car_inlet_names{"Combo", "AC", "DC", "MCS"};
void from_json(const json& j, CarInlet& value) {
    value = read_enum<CarInlet>(j, car_inlet_names);
}
void to_json(json& j, CarInlet value) {
    j = car_inlet_names.at(static_cast<std::size_t>(value));
}

constexpr std::array inlet_lock_policy_names{"lock_on_plug", "lock_before_power", "none"};
void from_json(const json& j, InletLockPolicy& value) {
    value = read_enum<InletLockPolicy>(j, inlet_lock_policy_names);
}
void to_json(json& j, InletLockPolicy value) {
    j = inlet_lock_policy_names.at(static_cast<std::size_t>(value));
}

constexpr std::array ac_hlc_trigger_names{"nominal_or_fallback", "five_percent_only"};
void from_json(const json& j, AcHlcTrigger& value) {
    value = read_enum<AcHlcTrigger>(j, ac_hlc_trigger_names);
}
void to_json(json& j, AcHlcTrigger value) {
    j = ac_hlc_trigger_names.at(static_cast<std::size_t>(value));
}

constexpr std::array iso_pwm_off_names{"drop_to_b", "hold_c"};
void from_json(const json& j, IsoPwmOff& value) {
    value = read_enum<IsoPwmOff>(j, iso_pwm_off_names);
}
void to_json(json& j, IsoPwmOff value) {
    j = iso_pwm_off_names.at(static_cast<std::size_t>(value));
}

constexpr std::array at_target_names{"stop", "idle"};
void from_json(const json& j, AtTarget& value) {
    value = read_enum<AtTarget>(j, at_target_names);
}
void to_json(json& j, AtTarget value) {
    j = at_target_names.at(static_cast<std::size_t>(value));
}

constexpr std::array protocol_fault_names{"off", "unoffered_energy_service", "unoffered_payment"};
void from_json(const json& j, ProtocolFault& value) {
    value = read_enum<ProtocolFault>(j, protocol_fault_names);
}
void to_json(json& j, ProtocolFault value) {
    j = protocol_fault_names.at(static_cast<std::size_t>(value));
}

constexpr std::array lock_fault_report_names{"session_stop", "cable_check"};
void from_json(const json& j, LockFaultReport& value) {
    value = read_enum<LockFaultReport>(j, lock_fault_report_names);
}
void to_json(json& j, LockFaultReport value) {
    j = lock_fault_report_names.at(static_cast<std::size_t>(value));
}

constexpr std::array control_mode_names{"Dynamic", "Scheduled"};
void from_json(const json& j, ControlMode& value) {
    value = read_enum<ControlMode>(j, control_mode_names);
}
void to_json(json& j, ControlMode value) {
    j = control_mode_names.at(static_cast<std::size_t>(value));
}

constexpr std::array lock_phase_names{"Unknown",   "Unlocked",   "Locking",     "Locked",
                                      "Unlocking", "LockFailed", "UnlockFailed"};
void from_json(const json& j, LockPhase& value) {
    value = read_enum<LockPhase>(j, lock_phase_names);
}
void to_json(json& j, LockPhase value) {
    j = lock_phase_names.at(static_cast<std::size_t>(value));
}

constexpr std::array lock_feedback_names{"Unknown", "Unlocked", "Locked"};
void from_json(const json& j, LockFeedback& value) {
    value = read_enum<LockFeedback>(j, lock_feedback_names);
}
void to_json(json& j, LockFeedback value) {
    j = lock_feedback_names.at(static_cast<std::size_t>(value));
}

constexpr std::array lock_confirmation_names{"pending", "trusted_command", "feedback", "bypassed"};
void from_json(const json& j, LockConfirmation& value) {
    value = read_enum<LockConfirmation>(j, lock_confirmation_names);
}
void to_json(json& j, LockConfirmation value) {
    j = lock_confirmation_names.at(static_cast<std::size_t>(value));
}

constexpr std::array lock_failure_names{"inlet_lock_failed", "inlet_unlock_failed"};
void from_json(const json& j, LockFailure& value) {
    value = read_enum<LockFailure>(j, lock_failure_names);
}
void to_json(json& j, LockFailure value) {
    j = lock_failure_names.at(static_cast<std::size_t>(value));
}

constexpr std::array lock_release_names{"proven", "forced"};
void from_json(const json& j, LockRelease& value) {
    value = read_enum<LockRelease>(j, lock_release_names);
}
void to_json(json& j, LockRelease value) {
    j = lock_release_names.at(static_cast<std::size_t>(value));
}

constexpr std::array state_names{"Disabled", "Unplugged", "Plugged", "SlacMatching", "V2GNegotiating", "AcBasic",
                                 "Charging", "Stopping",  "Done",    "NoCommonMode", "Faulted"};
void from_json(const json& j, State& value) {
    value = read_enum<State>(j, state_names);
}
void to_json(json& j, State value) {
    j = state_names.at(static_cast<std::size_t>(value));
}

constexpr std::array substate_names{
    "SAP",      "Auth20",           "Discovery20",       "Detail20",      "Discovery2",
    "Payment2", "CertificateProbe", "Selected",          "AwaitPwm",      "Transfer",
    "Paused",   "BcbToggling",      "ChargingPwmPaused", "ChargerPaused", "ChargerFault"};
void from_json(const json& j, Substate& value) {
    value = read_enum<Substate>(j, substate_names);
}
void to_json(json& j, Substate value) {
    j = substate_names.at(static_cast<std::size_t>(value));
}

constexpr std::array mismatch_reason_names{"no HLC offer", "SLAC failed", "no common protocol", "no common service",
                                           "no common payment"};
void from_json(const json& j, MismatchReason& value) {
    value = read_enum<MismatchReason>(j, mismatch_reason_names);
}
void to_json(json& j, MismatchReason value) {
    j = mismatch_reason_names.at(static_cast<std::size_t>(value));
}

constexpr std::array der_function_names{"OverFrequencyWattMode",
                                        "UnderFrequencyWattMode",
                                        "VoltWattMode",
                                        "VoltVarMode",
                                        "WattVarMode",
                                        "WattCosPhiMode",
                                        "DSOQSetpointProvision",
                                        "DSOCosPhiSetpointProvision",
                                        "DCInjectionRestriction",
                                        "ZeroCurrentMode",
                                        "OverVoltageFaultRideThroughMode",
                                        "UnderVoltageFaultRideThroughMode"};
void from_json(const json& j, DerFunction& value) {
    value = read_enum<DerFunction>(j, der_function_names);
}
void to_json(json& j, DerFunction value) {
    j = der_function_names.at(static_cast<std::size_t>(value));
}

bool compatible(CarProtocol p, CarService s, CarInlet inlet) {
    const bool ac =
        s == CarService::AC || s == CarService::AC_BPT || s == CarService::AC_DER_IEC || s == CarService::AC_DER_SAE;
    const bool mcs = s == CarService::MCS || s == CarService::MCS_BPT;
    if ((inlet == CarInlet::MCS) != mcs || (inlet == CarInlet::DC && ac) || (inlet == CarInlet::AC && !ac))
        return false;
    switch (p) {
    case CarProtocol::IEC61851:
        return s == CarService::AC;
    case CarProtocol::DIN70121:
        return s == CarService::DC;
    case CarProtocol::ISO15118_2:
        return s == CarService::AC || s == CarService::DC;
    case CarProtocol::ISO15118_20:
        return true;
    }
    return false;
}

bool valid_selection(const Selected& v) {
    if (v.protocol == CarProtocol::IEC61851)
        return v.service == CarService::AC && !v.payment;
    if (v.protocol == CarProtocol::ISO15118_2)
        return v.payment && (v.service == CarService::AC || v.service == CarService::DC);
    return v.payment == CarPayment::EIM && (v.protocol == CarProtocol::ISO15118_20 || v.service == CarService::DC);
}

bool valid_state(const StateReport& v) {
    if (v.state == State::V2GNegotiating)
        return v.substate && *v.substate <= Substate::AwaitPwm;
    if (v.state == State::Charging)
        return v.substate && *v.substate >= Substate::Transfer && *v.substate <= Substate::ChargerPaused;
    return !v.substate || (v.state == State::Faulted && v.substate == Substate::ChargerFault);
}

void from_json(const json& j, SocCurvePoint& v) {
    check_members(j, {"soc_pct", "current_fraction"});
    v.soc_pct = utilities::json_number<float>(j.at("soc_pct"));
    require(v.soc_pct >= 0 && v.soc_pct <= 100, "soc_pct out of range");
    v.current_fraction = utilities::json_number<float>(j.at("current_fraction"));
    require(v.current_fraction >= 0 && v.current_fraction <= 1, "current_fraction out of range");
}
void to_json(json& j, const SocCurvePoint& v) {
    j = json::object();
    j["soc_pct"] = v.soc_pct;
    j["current_fraction"] = v.current_fraction;
}

void from_json(const json& j, CarBattery& v) {
    check_members(j, {"capacity_wh", "initial_soc_pct", "target_soc_pct", "discharge_min_soc_pct", "soc_curve"});
    v.capacity_wh = utilities::json_number<float>(j.at("capacity_wh"));
    require(v.capacity_wh > 0, "capacity_wh out of range");
    v.initial_soc_pct = utilities::json_number<float>(j.at("initial_soc_pct"));
    require(v.initial_soc_pct >= 0 && v.initial_soc_pct <= 100, "initial_soc_pct out of range");
    v.target_soc_pct = utilities::json_number<float>(j.at("target_soc_pct"));
    require(v.target_soc_pct >= 0 && v.target_soc_pct <= 100, "target_soc_pct out of range");
    if (j.contains("discharge_min_soc_pct")) {
        v.discharge_min_soc_pct = utilities::json_number<float>(j.at("discharge_min_soc_pct"));
        require(v.discharge_min_soc_pct >= 0 && v.discharge_min_soc_pct <= 100, "discharge_min_soc_pct out of range");
    }
    if (j.contains("soc_curve")) {
        v.soc_curve = j.at("soc_curve").get<std::vector<SocCurvePoint>>();
        require(!v.soc_curve->empty(), "soc_curve is empty");
    }
    require(!v.soc_curve || (!v.soc_curve->empty() && std::adjacent_find(v.soc_curve->begin(), v.soc_curve->end(),
                                                                         [](const auto& a, const auto& b) {
                                                                             return a.soc_pct >= b.soc_pct;
                                                                         }) == v.soc_curve->end()),
            "incompatible CarBattery values");
}
void to_json(json& j, const CarBattery& v) {
    j = json::object();
    j["capacity_wh"] = v.capacity_wh;
    j["initial_soc_pct"] = v.initial_soc_pct;
    j["target_soc_pct"] = v.target_soc_pct;
    j["discharge_min_soc_pct"] = v.discharge_min_soc_pct;
    if (v.soc_curve)
        j["soc_curve"] = *v.soc_curve;
}

void from_json(const json& j, CarDer& v) {
    check_members(j, {"iec_functions", "stop_on_unsupported_functions", "cpd_rounds", "stop_on_invalid_control"});
    if (j.contains("iec_functions")) {
        v.iec_functions = j.at("iec_functions").get<std::vector<DerFunction>>();
        require_unique(v.iec_functions, "duplicate iec_functions");
    }
    if (j.contains("stop_on_unsupported_functions")) {
        v.stop_on_unsupported_functions = j.at("stop_on_unsupported_functions").get<bool>();
    }
    if (j.contains("cpd_rounds")) {
        v.cpd_rounds = utilities::json_number<int32_t>(j.at("cpd_rounds"));
        require(v.cpd_rounds >= 1 && v.cpd_rounds <= 65535, "cpd_rounds out of range");
    }
    if (j.contains("stop_on_invalid_control")) {
        v.stop_on_invalid_control = j.at("stop_on_invalid_control").get<bool>();
    }
}
void to_json(json& j, const CarDer& v) {
    j = json::object();
    j["iec_functions"] = v.iec_functions;
    j["stop_on_unsupported_functions"] = v.stop_on_unsupported_functions;
    j["cpd_rounds"] = v.cpd_rounds;
    j["stop_on_invalid_control"] = v.stop_on_invalid_control;
}

void from_json(const json& j, CarAc& v) {
    check_members(j, {"nominal_voltage", "voltage_min", "voltage_max", "max_current_a", "phases", "charging_current_a",
                      "min_current_a", "max_charge_power_w", "min_charge_power_w", "max_discharge_power_w",
                      "min_discharge_power_w", "der"});
    v.nominal_voltage = utilities::json_number<float>(j.at("nominal_voltage"));
    require(v.nominal_voltage > 0, "nominal_voltage out of range");
    v.voltage_min = utilities::json_number<float>(j.at("voltage_min"));
    require(v.voltage_min > 0, "voltage_min out of range");
    v.voltage_max = utilities::json_number<float>(j.at("voltage_max"));
    require(v.voltage_max > 0, "voltage_max out of range");
    v.max_current_a = utilities::json_number<float>(j.at("max_current_a"));
    require(v.max_current_a >= 0, "max_current_a out of range");
    v.phases = utilities::json_number<int32_t>(j.at("phases"));
    if (j.contains("charging_current_a")) {
        v.charging_current_a = utilities::json_number<float>(j.at("charging_current_a"));
        require(*v.charging_current_a >= 0, "charging_current_a out of range");
    }
    if (j.contains("min_current_a")) {
        v.min_current_a = utilities::json_number<float>(j.at("min_current_a"));
        require(v.min_current_a >= 0, "min_current_a out of range");
    }
    if (j.contains("max_charge_power_w")) {
        v.max_charge_power_w = utilities::json_number<float>(j.at("max_charge_power_w"));
        require(v.max_charge_power_w >= 0, "max_charge_power_w out of range");
    }
    if (j.contains("min_charge_power_w")) {
        v.min_charge_power_w = utilities::json_number<float>(j.at("min_charge_power_w"));
        require(v.min_charge_power_w >= 0, "min_charge_power_w out of range");
    }
    if (j.contains("max_discharge_power_w")) {
        v.max_discharge_power_w = utilities::json_number<float>(j.at("max_discharge_power_w"));
        require(v.max_discharge_power_w >= 0, "max_discharge_power_w out of range");
    }
    if (j.contains("min_discharge_power_w")) {
        v.min_discharge_power_w = utilities::json_number<float>(j.at("min_discharge_power_w"));
        require(v.min_discharge_power_w >= 0, "min_discharge_power_w out of range");
    }
    if (j.contains("der")) {
        v.der = j.at("der").get<CarDer>();
    }
    require(v.phases == 1 || v.phases == 3, "incompatible CarAc values");
    require(v.voltage_min <= v.nominal_voltage && v.nominal_voltage <= v.voltage_max, "incompatible CarAc values");
    require(v.min_current_a <= v.max_current_a && v.charging_current_a.value_or(0) <= v.max_current_a,
            "incompatible CarAc values");
    require(v.min_charge_power_w <= v.max_charge_power_w && v.min_discharge_power_w <= v.max_discharge_power_w,
            "incompatible CarAc values");
}
void to_json(json& j, const CarAc& v) {
    j = json::object();
    j["nominal_voltage"] = v.nominal_voltage;
    j["voltage_min"] = v.voltage_min;
    j["voltage_max"] = v.voltage_max;
    j["max_current_a"] = v.max_current_a;
    j["phases"] = v.phases;
    if (v.charging_current_a)
        j["charging_current_a"] = *v.charging_current_a;
    j["min_current_a"] = v.min_current_a;
    j["max_charge_power_w"] = v.max_charge_power_w;
    j["min_charge_power_w"] = v.min_charge_power_w;
    j["max_discharge_power_w"] = v.max_discharge_power_w;
    j["min_discharge_power_w"] = v.min_discharge_power_w;
    j["der"] = v.der;
}

void from_json(const json& j, CarDc& v) {
    check_members(j, {"max_current_a", "max_power_w", "voltage_min", "voltage_max", "target_current_a",
                      "target_voltage_v", "max_discharge_current_a", "max_discharge_power_w", "min_discharge_power_w",
                      "discharge_target_current_a"});
    v.max_current_a = utilities::json_number<float>(j.at("max_current_a"));
    require(v.max_current_a > 0, "max_current_a out of range");
    v.max_power_w = utilities::json_number<float>(j.at("max_power_w"));
    require(v.max_power_w > 0, "max_power_w out of range");
    v.voltage_min = utilities::json_number<float>(j.at("voltage_min"));
    require(v.voltage_min >= 0, "voltage_min out of range");
    v.voltage_max = utilities::json_number<float>(j.at("voltage_max"));
    require(v.voltage_max > 0, "voltage_max out of range");
    v.target_current_a = utilities::json_number<float>(j.at("target_current_a"));
    require(v.target_current_a >= 0, "target_current_a out of range");
    v.target_voltage_v = utilities::json_number<float>(j.at("target_voltage_v"));
    require(v.target_voltage_v > 0, "target_voltage_v out of range");
    if (j.contains("max_discharge_current_a")) {
        v.max_discharge_current_a = utilities::json_number<float>(j.at("max_discharge_current_a"));
        require(v.max_discharge_current_a >= 0, "max_discharge_current_a out of range");
    }
    if (j.contains("max_discharge_power_w")) {
        v.max_discharge_power_w = utilities::json_number<float>(j.at("max_discharge_power_w"));
        require(v.max_discharge_power_w >= 0, "max_discharge_power_w out of range");
    }
    if (j.contains("min_discharge_power_w")) {
        v.min_discharge_power_w = utilities::json_number<float>(j.at("min_discharge_power_w"));
        require(v.min_discharge_power_w >= 0, "min_discharge_power_w out of range");
    }
    if (j.contains("discharge_target_current_a")) {
        v.discharge_target_current_a = utilities::json_number<float>(j.at("discharge_target_current_a"));
        require(v.discharge_target_current_a >= 0, "discharge_target_current_a out of range");
    }
    require(v.voltage_min <= v.target_voltage_v && v.target_voltage_v <= v.voltage_max, "incompatible CarDc values");
    require(v.min_discharge_power_w <= v.max_discharge_power_w, "incompatible CarDc values");
}
void to_json(json& j, const CarDc& v) {
    j = json::object();
    j["max_current_a"] = v.max_current_a;
    j["max_power_w"] = v.max_power_w;
    j["voltage_min"] = v.voltage_min;
    j["voltage_max"] = v.voltage_max;
    j["target_current_a"] = v.target_current_a;
    j["target_voltage_v"] = v.target_voltage_v;
    j["max_discharge_current_a"] = v.max_discharge_current_a;
    j["max_discharge_power_w"] = v.max_discharge_power_w;
    j["min_discharge_power_w"] = v.min_discharge_power_w;
    j["discharge_target_current_a"] = v.discharge_target_current_a;
}

void from_json(const json& j, CarSession& v) {
    check_members(j, {"departure_time_s", "e_amount_wh", "control_mode", "pnc_force_cert_install", "curve"});
    if (j.contains("departure_time_s")) {
        v.departure_time_s = utilities::json_number<int32_t>(j.at("departure_time_s"));
        require(v.departure_time_s >= 0, "departure_time_s out of range");
    }
    if (j.contains("e_amount_wh")) {
        v.e_amount_wh = utilities::json_number<int32_t>(j.at("e_amount_wh"));
        require(v.e_amount_wh >= 0, "e_amount_wh out of range");
    }
    if (j.contains("control_mode")) {
        v.control_mode = j.at("control_mode").get<ControlMode>();
    }
    if (j.contains("pnc_force_cert_install")) {
        v.pnc_force_cert_install = j.at("pnc_force_cert_install").get<bool>();
    }
    if (j.contains("curve")) {
        v.curve = j.at("curve").get<ChargingCurve>();
        for (const auto& point : v.curve->points) {
            require(point.t_offset_ms >= 0 && point.current_a >= 0 && point.ramp_ms.value_or(0) >= 0,
                    "negative session curve value");
        }
    }
}
void to_json(json& j, const CarSession& v) {
    j = json::object();
    j["departure_time_s"] = v.departure_time_s;
    j["e_amount_wh"] = v.e_amount_wh;
    j["control_mode"] = v.control_mode;
    j["pnc_force_cert_install"] = v.pnc_force_cert_install;
    if (v.curve)
        j["curve"] = *v.curve;
}

std::string serialize(const CarSession& value) {
    return nlohmann::json(value).dump(json_indent);
}
std::ostream& operator<<(std::ostream& os, const CarSession& value) {
    return os << serialize(value);
}
template <> CarSession deserialize(std::string_view value) {
    return utilities::parse_json<CarSession>(value);
}

void from_json(const json& j, BehaviorSet& v) {
    check_members(j, {"inlet_lock", "slac_fallback_s", "ac_hlc_trigger", "on_pwm_off_during_iso", "at_target",
                      "protocol_fault", "lock_fault_report"});
    v.inlet_lock = j.at("inlet_lock").get<InletLockPolicy>();
    v.slac_fallback_s = utilities::json_number<int32_t>(j.at("slac_fallback_s"));
    require(v.slac_fallback_s >= 0, "slac_fallback_s out of range");
    v.ac_hlc_trigger = j.at("ac_hlc_trigger").get<AcHlcTrigger>();
    v.on_pwm_off_during_iso = j.at("on_pwm_off_during_iso").get<IsoPwmOff>();
    v.at_target = j.at("at_target").get<AtTarget>();
    v.protocol_fault = j.value("protocol_fault", ProtocolFault::Off);
    v.lock_fault_report = j.value("lock_fault_report", LockFaultReport::SessionStop);
}
void to_json(json& j, const BehaviorSet& v) {
    j = json::object();
    j["inlet_lock"] = v.inlet_lock;
    j["slac_fallback_s"] = v.slac_fallback_s;
    j["ac_hlc_trigger"] = v.ac_hlc_trigger;
    j["on_pwm_off_during_iso"] = v.on_pwm_off_during_iso;
    j["at_target"] = v.at_target;
    j["protocol_fault"] = v.protocol_fault;
    j["lock_fault_report"] = v.lock_fault_report;
}

std::string serialize(const BehaviorSet& value) {
    return nlohmann::json(value).dump(json_indent);
}
std::ostream& operator<<(std::ostream& os, const BehaviorSet& value) {
    return os << serialize(value);
}
template <> BehaviorSet deserialize(std::string_view value) {
    return utilities::parse_json<BehaviorSet>(value);
}

void from_json(const json& j, CarProfile& v) {
    check_members(j,
                  {"mode", "protocols", "services", "payment", "inlet", "battery", "ac", "dc", "session", "behaviors"});
    v.mode = j.at("mode").get<CarMode>();
    v.protocols = j.at("protocols").get<std::vector<CarProtocol>>();
    require(!v.protocols.empty(), "protocols is empty");
    require_unique(v.protocols, "duplicate protocols");
    v.services = j.at("services").get<std::vector<CarService>>();
    require(!v.services.empty(), "services is empty");
    require_unique(v.services, "duplicate services");
    v.payment = j.at("payment").get<std::vector<CarPayment>>();
    require(!v.payment.empty(), "payment is empty");
    require_unique(v.payment, "duplicate payment");
    v.inlet = j.at("inlet").get<CarInlet>();
    v.battery = j.at("battery").get<CarBattery>();
    v.ac = j.at("ac").get<CarAc>();
    v.dc = j.at("dc").get<CarDc>();
    if (j.contains("session")) {
        v.session = j.at("session").get<CarSession>();
    }
    v.behaviors = j.at("behaviors").get<BehaviorSet>();
    require(v.behaviors.protocol_fault == ProtocolFault::Off or v.protocols == std::vector{CarProtocol::ISO15118_2},
            "protocol_fault requires protocols [ISO15118_2]");
    require(std::any_of(v.protocols.begin(), v.protocols.end(),
                        [&](auto p) {
                            return std::any_of(v.services.begin(), v.services.end(),
                                               [&](auto s) { return compatible(p, s, v.inlet); });
                        }),
            "incompatible CarProfile values");
}
void to_json(json& j, const CarProfile& v) {
    j = json::object();
    j["mode"] = v.mode;
    j["protocols"] = v.protocols;
    j["services"] = v.services;
    j["payment"] = v.payment;
    j["inlet"] = v.inlet;
    j["battery"] = v.battery;
    j["ac"] = v.ac;
    j["dc"] = v.dc;
    j["session"] = v.session;
    j["behaviors"] = v.behaviors;
}

std::string serialize(const CarProfile& value) {
    return nlohmann::json(value).dump(json_indent);
}
std::ostream& operator<<(std::ostream& os, const CarProfile& value) {
    return os << serialize(value);
}
template <> CarProfile deserialize(std::string_view value) {
    return utilities::parse_json<CarProfile>(value);
}

void from_json(const json& j, Selected& v) {
    check_members(j, {"protocol", "service", "payment"});
    v.protocol = j.at("protocol").get<CarProtocol>();
    v.service = j.at("service").get<CarService>();
    if (!j.at("payment").is_null()) {
        v.payment = j.at("payment").get<CarPayment>();
    }
    require(valid_selection(v), "incompatible Selected values");
}
void to_json(json& j, const Selected& v) {
    j = json::object();
    j["protocol"] = v.protocol;
    j["service"] = v.service;
    j["payment"] = v.payment ? json(*v.payment) : json(nullptr);
}

std::string serialize(const Selected& value) {
    return nlohmann::json(value).dump(json_indent);
}
std::ostream& operator<<(std::ostream& os, const Selected& value) {
    return os << serialize(value);
}
template <> Selected deserialize(std::string_view value) {
    return utilities::parse_json<Selected>(value);
}

void from_json(const json& j, StateReport& v) {
    check_members(j, {"state", "substate"});
    v.state = j.at("state").get<State>();
    if (!j.at("substate").is_null()) {
        v.substate = j.at("substate").get<Substate>();
    }
    require(valid_state(v), "incompatible StateReport values");
}
void to_json(json& j, const StateReport& v) {
    j = json::object();
    j["state"] = v.state;
    j["substate"] = v.substate ? json(*v.substate) : json(nullptr);
}

std::string serialize(const StateReport& value) {
    return nlohmann::json(value).dump(json_indent);
}
std::ostream& operator<<(std::ostream& os, const StateReport& value) {
    return os << serialize(value);
}
template <> StateReport deserialize(std::string_view value) {
    return utilities::parse_json<StateReport>(value);
}

void from_json(const json& j, NoCommonMode& v) {
    check_members(j, {"reason"});
    v.reason = j.at("reason").get<MismatchReason>();
}
void to_json(json& j, const NoCommonMode& v) {
    j = json::object();
    j["reason"] = v.reason;
}

std::string serialize(const NoCommonMode& value) {
    return nlohmann::json(value).dump(json_indent);
}
std::ostream& operator<<(std::ostream& os, const NoCommonMode& value) {
    return os << serialize(value);
}
template <> NoCommonMode deserialize(std::string_view value) {
    return utilities::parse_json<NoCommonMode>(value);
}

void from_json(const json& j, InletLockReport& v) {
    check_members(j, {"state", "lock_state", "confirmation", "bypassed", "reason", "release"});
    v.state = j.at("state").get<LockPhase>();
    v.lock_state = j.at("lock_state").get<LockFeedback>();
    v.confirmation = j.at("confirmation").get<LockConfirmation>();
    v.bypassed = j.at("bypassed").get<bool>();
    if (j.contains("release")) {
        v.release = j.at("release").get<LockRelease>();
    }
    if (j.contains("reason")) {
        v.reason = j.at("reason").get<LockFailure>();
    }
}
void to_json(json& j, const InletLockReport& v) {
    j = json::object();
    j["state"] = v.state;
    j["lock_state"] = v.lock_state;
    j["confirmation"] = v.confirmation;
    j["bypassed"] = v.bypassed;
    if (v.reason)
        j["reason"] = *v.reason;
    if (v.release)
        j["release"] = *v.release;
}

std::string serialize(const InletLockReport& value) {
    return nlohmann::json(value).dump(json_indent);
}
std::ostream& operator<<(std::ostream& os, const InletLockReport& value) {
    return os << serialize(value);
}
template <> InletLockReport deserialize(std::string_view value) {
    return utilities::parse_json<InletLockReport>(value);
}

std::string serialize(const CarProtocol& value) {
    return nlohmann::json(value).dump(json_indent);
}
std::ostream& operator<<(std::ostream& os, const CarProtocol& value) {
    return os << serialize(value);
}
template <> CarProtocol deserialize(std::string_view value) {
    return utilities::parse_json<CarProtocol>(value);
}

std::string serialize(const CarService& value) {
    return nlohmann::json(value).dump(json_indent);
}
std::ostream& operator<<(std::ostream& os, const CarService& value) {
    return os << serialize(value);
}
template <> CarService deserialize(std::string_view value) {
    return utilities::parse_json<CarService>(value);
}

std::string serialize(const CarPayment& value) {
    return nlohmann::json(value).dump(json_indent);
}
std::ostream& operator<<(std::ostream& os, const CarPayment& value) {
    return os << serialize(value);
}
template <> CarPayment deserialize(std::string_view value) {
    return utilities::parse_json<CarPayment>(value);
}

std::string serialize(const DerFunction& value) {
    return nlohmann::json(value).dump(json_indent);
}
std::ostream& operator<<(std::ostream& os, const DerFunction& value) {
    return os << serialize(value);
}
template <> DerFunction deserialize(std::string_view value) {
    return utilities::parse_json<DerFunction>(value);
}

void from_json(const json& j, BehaviorsPatch& patch) {
    check_members(j, {"inlet_lock", "ac_hlc_trigger", "slac_fallback_s", "at_target", "on_pwm_off_during_iso",
                      "protocol_fault", "lock_fault_report"});
    auto merged = json(BehaviorSet{});
    merged.update(j);
    for (auto& item : merged.items())
        if (item.value().is_null())
            item.value() = json(BehaviorSet{}).at(item.key());
    merged.get<BehaviorSet>();
    patch.edits = j;
}
void to_json(json& j, const BehaviorsPatch& v) {
    j = v.edits;
}
void from_json(const json&, ResetCar&) {
}
void to_json(json& j, const ResetCar&) {
    j = json::object();
}

std::string serialize(const BehaviorsPatch& value) {
    return nlohmann::json(value).dump(json_indent);
}
std::ostream& operator<<(std::ostream& os, const BehaviorsPatch& value) {
    return os << serialize(value);
}
template <> BehaviorsPatch deserialize(std::string_view value) {
    return utilities::parse_json<BehaviorsPatch>(value);
}

std::string serialize(const ResetCar& value) {
    return nlohmann::json(value).dump(json_indent);
}
std::ostream& operator<<(std::ostream& os, const ResetCar& value) {
    return os << serialize(value);
}
template <> ResetCar deserialize(std::string_view value) {
    return utilities::parse_json<ResetCar>(value);
}

void from_json(const json& j, ForceUnlock&) {
    check_members(j, {});
}
void to_json(json& j, const ForceUnlock&) {
    j = json::object();
}
std::string serialize(const ForceUnlock& value) {
    return nlohmann::json(value).dump(json_indent);
}
std::ostream& operator<<(std::ostream& os, const ForceUnlock& value) {
    return os << serialize(value);
}
template <> ForceUnlock deserialize(std::string_view value) {
    return utilities::parse_json<ForceUnlock>(value);
}

void from_json(const json& j, CarProfilePatch& patch) {
    check_members(j, {"request_id", "mode", "protocols", "services", "payment", "inlet", "battery", "ac", "dc",
                      "behaviors", "session"});
    if (j.contains("mode") && !j.at("mode").is_null())
        j.at("mode").get<CarMode>();
    for (const auto key : {"battery", "ac", "dc", "session", "behaviors"})
        if (j.contains(key))
            require(j.at(key).is_object() || j.at(key).is_null(), key);
    if (j.contains("behaviors") && !j.at("behaviors").is_null())
        j.at("behaviors").get<BehaviorsPatch>();
    if (j.contains("protocols") && !j.at("protocols").is_null())
        j.at("protocols").get<std::vector<CarProtocol>>();
    if (j.contains("services") && !j.at("services").is_null())
        j.at("services").get<std::vector<CarService>>();
    if (j.contains("payment") && !j.at("payment").is_null())
        j.at("payment").get<std::vector<CarPayment>>();
    if (j.contains("inlet") && !j.at("inlet").is_null())
        j.at("inlet").get<CarInlet>();
    patch.edits = j;
    if (j.contains("request_id")) {
        patch.request_id = j.at("request_id").get<std::string>();
        patch.edits.erase("request_id");
    }
}
void to_json(json& j, const CarProfilePatch& patch) {
    j = patch.edits;
    if (patch.request_id)
        j["request_id"] = *patch.request_id;
}

std::string serialize(const CarProfilePatch& value) {
    return nlohmann::json(value).dump(json_indent);
}
std::ostream& operator<<(std::ostream& os, const CarProfilePatch& value) {
    return os << serialize(value);
}
template <> CarProfilePatch deserialize(std::string_view value) {
    return utilities::parse_json<CarProfilePatch>(value);
}

BehaviorSet merge_patch(const BehaviorSet& behaviors, const BehaviorsPatch& patch) {
    auto next = json(behaviors);
    next.merge_patch(patch.edits.get<BehaviorsPatch>().edits);
    auto resolved = json(BehaviorSet{});
    resolved.update(next);
    return resolved.get<BehaviorSet>();
}

CarProfile merge_patch(const CarProfile& car, const CarProfilePatch& patch) {
    auto next = json(car);
    next.merge_patch(patch.edits.get<CarProfilePatch>().edits);
    if (next.contains("behaviors")) {
        auto resolved = json(BehaviorSet{});
        resolved.update(next.at("behaviors"));
        next["behaviors"] = std::move(resolved);
    }
    return next.get<CarProfile>();
}

} // namespace everest::lib::API::V1_0::types::ev_controller
