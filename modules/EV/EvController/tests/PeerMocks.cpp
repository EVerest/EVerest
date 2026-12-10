// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "PeerMocks.hpp"

#include <sstream>
#include <string>

namespace module::test {

namespace {

std::string to_string(bool v) {
    return v ? "true" : "false";
}

std::string to_string(double v) {
    std::ostringstream os;
    os << v;
    return os.str();
}

std::string to_string(::types::ev_board_support::EvCpState s) {
    return ::types::ev_board_support::ev_cp_state_to_string(s);
}

std::string to_string(::types::iso15118::EnergyTransferMode m) {
    return ::types::iso15118::energy_transfer_mode_to_string(m);
}

std::string to_string(everest::lib::API::V1_0::types::ev_controller::PaymentOption o) {
    using PO = everest::lib::API::V1_0::types::ev_controller::PaymentOption;
    return o == PO::Contract ? "Contract" : "ExternalPayment";
}

} // namespace

void MockBoardSupport::call_enable(bool value) {
    records.emplace_back("enable(value=" + to_string(value) + ")");
}

void MockBoardSupport::call_set_cp_state(::types::ev_board_support::EvCpState cp_state) {
    records.emplace_back("set_cp_state(cp_state=" + to_string(cp_state) + ")");
}

void MockBoardSupport::call_allow_power_on(bool value) {
    records.emplace_back("allow_power_on(value=" + to_string(value) + ")");
}

void MockBoardSupport::call_diode_fail(bool value) {
    records.emplace_back("diode_fail(value=" + to_string(value) + ")");
}

void MockBoardSupport::call_set_ac_max_current(double current) {
    records.emplace_back("set_ac_max_current(current=" + to_string(current) + ")");
}

void MockBoardSupport::call_set_three_phases(bool three_phases) {
    records.emplace_back("set_three_phases(three_phases=" + to_string(three_phases) + ")");
}

void MockBoardSupport::call_set_rcd_error(double rcd_current_mA) {
    records.emplace_back("set_rcd_error(rcd_current_mA=" + to_string(rcd_current_mA) + ")");
}

bool MockIso15118Ev::call_start_charging(const CarProfile& start, IsoStartBehaviors behaviors) {
    const auto fault = behaviors.protocol_fault;
    const auto mode = transfer_mode(start.services.front(), start.ac.phases);
    std::ostringstream os;
    os << "start_charging(mode=" << to_string(mode)
       << ",payment=" << (start.payment.front() == car_api::CarPayment::Contract ? "Contract" : "ExternalPayment")
       << ",departure_time=" << start.session.departure_time_s << ",e_amount=" << start.session.e_amount_wh;
    if (fault != car_api::ProtocolFault::Off) {
        os << ",protocol_fault="
           << (fault == car_api::ProtocolFault::UnofferedEnergyService ? "unoffered_energy_service"
                                                                       : "unoffered_payment");
    }
    if (behaviors.lock_fault_report == car_api::LockFaultReport::CableCheck) {
        os << ",lock_fault_report=cable_check";
    }
    os << ")";
    records.emplace_back(os.str());
    return next_start_charging_result;
}

void MockIso15118Ev::call_stop_charging() {
    records.emplace_back("stop_charging()");
}

void MockIso15118Ev::call_pause_charging() {
    records.emplace_back("pause_charging()");
}

void MockIso15118Ev::call_set_fault() {
    records.emplace_back("set_fault()");
}

void MockIso15118Ev::call_set_dc_params(const ::types::iso15118::DcEvParameters& params) {
    std::ostringstream os;
    os << "set_dc_params(target_current=" << to_string(params.target_current.value_or(-1))
       << ",target_voltage=" << to_string(params.target_voltage.value_or(-1))
       << ",max_current_limit=" << to_string(params.max_current_limit.value_or(-1))
       << ",max_power_limit=" << to_string(params.max_power_limit.value_or(-1))
       << ",max_voltage_limit=" << to_string(params.max_voltage_limit.value_or(-1))
       << ",min_voltage_limit=" << to_string(params.min_voltage_limit.value_or(-1))
       << ",energy_capacity=" << to_string(params.energy_capacity.value_or(-1)) << ")";
    records.emplace_back(os.str());
}

void MockIso15118Ev::call_update_soc(double soc) {
    records.emplace_back("update_soc(SoC=" + to_string(soc) + ")");
}

void MockIso15118Ev::call_abort_charging() {
    records.emplace_back("abort_charging()");
}

void MockIso15118Ev::call_cp_state_changed(::types::iso15118::CpState cp_state) {
    records.emplace_back("cp_state_changed(cp_state=" + ::types::iso15118::cp_state_to_string(cp_state) + ")");
}

void MockIso15118Ev::call_update_present_values(const ::types::iso15118::EvPresentValues& values) {
    std::ostringstream os;
    os << "update_present_values(";
    if (values.present_voltage) {
        os << "present_voltage=" << to_string(*values.present_voltage);
    } else {
        os << "present_voltage=unset";
    }
    if (values.present_active_power) {
        os << ",present_active_power=" << to_string(*values.present_active_power);
    } else {
        os << ",present_active_power=unset";
    }
    os << ")";
    records.emplace_back(os.str());
}

void MockEvSlac::call_reset() {
    records.emplace_back("reset()");
}

bool MockEvSlac::call_trigger_matching() {
    records.emplace_back("trigger_matching()");
    return next_trigger_matching_result;
}

void MockKvs::call_store(const std::string& key, const Value& /*value*/) {
    records.emplace_back("store(key=" + key + ")");
}

MockKvs::Value MockKvs::call_load(const std::string& key) {
    records.emplace_back("load(key=" + key + ")");
    return next_load_value;
}

void MockKvs::call_delete(const std::string& key) {
    records.emplace_back("delete(key=" + key + ")");
}

bool MockKvs::call_exists(const std::string& key) {
    records.emplace_back("exists(key=" + key + ")");
    return next_exists_result;
}

} // namespace module::test
