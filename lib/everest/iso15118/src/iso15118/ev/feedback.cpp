// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <iso15118/ev/feedback.hpp>

#include <utility>

#include <iso15118/detail/helper.hpp>

namespace iso15118::ev {

Feedback::Feedback(feedback::Callbacks callbacks_) : callbacks(std::move(callbacks_)) {
}

void Feedback::connected(const io::Ipv6EndPoint& endpoint) const {
    call_if_available(callbacks.connected, endpoint);
}

void Feedback::v2g_message(const V2gMessageType& type) const {
    call_if_available(callbacks.v2g_message, type);
}

void Feedback::signal(feedback::Signal signal) const {
    call_if_available(callbacks.signal, signal);
}

void Feedback::ac_voltage_out_of_range(float voltage) const {
    call_if_available(callbacks.ac_voltage_out_of_range, voltage);
}

void Feedback::selected(const config::Selection& selection) const {
    call_if_available(callbacks.selected, selection);
}

void Feedback::no_match(const config::SelectionMismatch& mismatch) const {
    call_if_available(callbacks.no_match, mismatch);
}

void Feedback::selected_protocol(ProtocolId protocol) const {
    call_if_available(callbacks.selected_protocol, protocol);
}

void Feedback::evse_id(const std::string& id) const {
    call_if_available(callbacks.evse_id, id);
}

void Feedback::dc_evse_present_limits(const feedback::DcMaximumLimits& limits) const {
    call_if_available(callbacks.dc_evse_present_limits, limits);
}

void Feedback::dc_evse_present_values(float voltage, float current) const {
    call_if_available(callbacks.dc_evse_present_values, voltage, current);
}

void Feedback::pause_from_charger() const {
    call_if_available(callbacks.pause_from_charger);
}

void Feedback::pnc_contract_installed(const std::string& contract_chain_pem, const std::string& contract_key_pem,
                                      const std::string& emaid) const {
    call_if_available(callbacks.pnc_contract_installed, contract_chain_pem, contract_key_pem, emaid);
}

void Feedback::timed_out() const {
    call_if_available(callbacks.timed_out);
}

void Feedback::stopped() const {
    call_if_available(callbacks.stopped);
}

void Feedback::welding_detection_failed(float last_voltage_v, int cycles) const {
    call_if_available(callbacks.welding_detection_failed, last_voltage_v, cycles);
}

void Feedback::selection_phase(config::Phase phase) const {
    call_if_available(callbacks.selection_phase, phase);
}

void Feedback::session_stop_acknowledged() const {
    call_if_available(callbacks.session_stop_acknowledged);
}

void Feedback::invalid_sap() const {
    call_if_available(callbacks.invalid_sap);
}

void Feedback::power_delivery_start_sent() {
    call_if_available(std::exchange(callbacks.power_delivery_start_sent, {}));
}

void Feedback::power_delivery_stop_sent() const {
    call_if_available(callbacks.power_delivery_stop_sent);
}

void Feedback::power_delivery_stopped() const {
    call_if_available(callbacks.power_delivery_stopped);
}

void Feedback::evse_session_info(const d20::EVSESessionInfo& info) const {
    call_if_available(callbacks.evse_session_info, info);
}

void Feedback::ev_power_ready() const {
    call_if_available(callbacks.ev_power_ready);
}

void Feedback::dc_power_on() const {
    call_if_available(callbacks.dc_power_on);
}

void Feedback::stop_from_charger() const {
    call_if_available(callbacks.stop_from_charger);
}

void Feedback::ac_limits(const message_20::datatypes::AC_CPDResEnergyTransferMode& mode) const {
    call_if_available(callbacks.ac_limits, mode);
}

void Feedback::ac_bpt_limits(const message_20::datatypes::BPT_AC_CPDResEnergyTransferMode& mode) const {
    call_if_available(callbacks.ac_bpt_limits, mode);
}

void Feedback::dc_bpt_limits(const message_20::datatypes::BPT_DC_CPDResEnergyTransferMode& mode) const {
    call_if_available(callbacks.dc_bpt_limits, mode);
}

void Feedback::ac_der_limits(const message_20::datatypes::DER_AC_CPDResEnergyTransferMode& mode) const {
    call_if_available(callbacks.ac_der_limits, mode);
}

void Feedback::ac_evse_max_current(float current) const {
    call_if_available(callbacks.ac_evse_max_current, current);
}

void Feedback::ac_target_power(const iso15118::d20::AcTargetPower& target) const {
    call_if_available(callbacks.ac_target_power, target);
}

void Feedback::der_control(const message_20::datatypes::DER_Dynamic_AC_CLResControlMode& mode) const {
    call_if_available(callbacks.der_control, mode);
}

void Feedback::der_control_scheduled(const message_20::datatypes::DER_Scheduled_AC_CLResControlMode& mode) const {
    call_if_available(callbacks.der_control_scheduled, mode);
}

void Feedback::der_curves(const message_20::datatypes::DerControl& control) const {
    call_if_available(callbacks.der_curves, control);
}

void Feedback::sae_cpd_limits(const message_20::datatypes::sae::DER_SAE_AC_CPDResEnergyTransferMode& mode,
                              const d20::der::DerControlProblems& problems) const {
    call_if_available(callbacks.sae_cpd_limits, mode, problems);
}

void Feedback::sae_der_control(const message_20::datatypes::sae::DER_Dynamic_AC_CLResControlMode& mode,
                               const d20::der::DerControlProblems& problems) const {
    call_if_available(callbacks.sae_der_control, mode, problems);
}

void Feedback::sae_enabled_modes(std::uint32_t modes) const {
    call_if_available(callbacks.sae_enabled_modes, modes);
}

void Feedback::iec_demanded_functions(std::uint32_t functions) const {
    call_if_available(callbacks.iec_demanded_functions, functions);
}

} // namespace iso15118::ev
