// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include <iso15118/d20/ac_powers.hpp>
#include <iso15118/ev/config/preferences.hpp>
#include <iso15118/ev/d20/der/sae_validation.hpp>
#include <iso15118/ev/d20/evse_session_info.hpp>
#include <iso15118/io/ipv6_endpoint.hpp>
#include <iso15118/message/ac_charge_loop.hpp>
#include <iso15118/message/ac_charge_parameter_discovery.hpp>
#include <iso15118/message/ac_der_iec_charge_loop.hpp>
#include <iso15118/message/ac_der_iec_charge_parameter_discovery.hpp>
#include <iso15118/message/ac_der_sae_charge_loop.hpp>
#include <iso15118/message/ac_der_sae_charge_parameter_discovery.hpp>
#include <iso15118/message/dc_charge_parameter_discovery.hpp>
#include <iso15118/message/session_setup.hpp>
#include <iso15118/message/type.hpp>
#include <iso15118/message/v2g_message_type.hpp>
#include <iso15118/session/feedback.hpp>
#include <iso15118/session/protocol.hpp>

namespace iso15118::ev::feedback {

enum class Signal {
    DLINK_TERMINATE, // session ended, link may be torn down
    DLINK_PAUSE,     // session paused, keep the link for a resume
    DLINK_ERROR,     // no session was established (SDP timeout, connect/handshake failure) or teardown
};

// SECC limits from the DC charge parameter discovery, in the SECC-side shape.
using DcMaximumLimits = iso15118::session::feedback::DcMaximumLimits;

struct Callbacks {
    std::function<void(const io::Ipv6EndPoint&)> connected;
    std::function<void(const V2gMessageType&)> v2g_message;
    std::function<void(Signal)> signal;
    std::function<void(ProtocolId)> selected_protocol;
    std::function<void(const std::string&)> evse_id;
    std::function<void(const DcMaximumLimits&)> dc_evse_present_limits;
    // Live voltage and current the SECC reports in the DC charge loop, in V and A.
    std::function<void(float, float)> dc_evse_present_values;
    std::function<void()> pause_from_charger;
    // Plug & Charge: contract installed via CertificateInstallation (chain PEM leaf first, key PEM, eMAID).
    std::function<void(const std::string&, const std::string&, const std::string&)> pnc_contract_installed;
    // Fired when the response watchdog expires (a sent request got no response in
    // time). Distinct from stopped, which fires on every session end.
    std::function<void()> timed_out;
    std::function<void()> stopped;
    // ISO 15118-2, DIN, and ISO 15118-20 DC-family: the SECC accepted PowerDelivery(Stop); CP may return to B.
    std::function<void()> power_delivery_stopped;
    // NaN with zero cycles when welding fails before any accepted response.
    std::function<void(float last_voltage_v, int cycles)> welding_detection_failed;
    std::function<void(const d20::EVSESessionInfo&)> evse_session_info;
    std::function<void()> ev_power_ready;
    std::function<void()> dc_power_on;
    std::function<void()> stop_from_charger;
    std::function<void(const message_20::datatypes::AC_CPDResEnergyTransferMode&)> ac_limits;
    std::function<void(const message_20::datatypes::BPT_AC_CPDResEnergyTransferMode&)> ac_bpt_limits;
    // The DER response derives from the AC one and adds the discharge limits, the operating
    // mode and the grid-connection mode. Binding it to ac_limits would slice all of those off.
    std::function<void(const message_20::datatypes::DER_AC_CPDResEnergyTransferMode&)> ac_der_limits;
    std::function<void(const message_20::datatypes::BPT_DC_CPDResEnergyTransferMode&)> dc_bpt_limits;
    // ISO 15118-2: EVSEMaxCurrent per phase in A, from the AC ChargeParameterDiscovery offer and
    // each ChargingStatus response that carries it.
    std::function<void(float)> ac_evse_max_current;
    // Set point from a Dynamic or Scheduled AC charge loop response.
    std::function<void(const iso15118::d20::AcTargetPower&)> ac_target_power;
    std::function<void(const message_20::datatypes::DER_Dynamic_AC_CLResControlMode&)> der_control;
    std::function<void(const message_20::datatypes::DER_Scheduled_AC_CLResControlMode&)> der_control_scheduled;
    std::function<void(const message_20::datatypes::DerControl&)> der_curves;
    // AC_DER_SAE blocks with the validate_der_control problems found in them and an entry naming the
    // enabled functions the EV does not support, empty when neither applies.
    std::function<void(const message_20::datatypes::sae::DER_SAE_AC_CPDResEnergyTransferMode&,
                       const d20::der::DerControlProblems&)>
        sae_cpd_limits;
    std::function<void(const message_20::datatypes::sae::DER_Dynamic_AC_CLResControlMode&,
                       const d20::der::DerControlProblems&)>
        sae_der_control;
    // AC_DER_SAE: the EnabledModes the EV echoes next, as sae_function_bit() positions (AMD1 Table
    // M.6). Fired before the block that set them is forwarded: before sae_cpd_limits once per CPD
    // round, and before sae_der_control in the charge loop only when the mask changes. A block that
    // stops the session fires none, so the last reported set stays the one in force.
    std::function<void(std::uint32_t)> sae_enabled_modes;
    // AC_DER_IEC: the selected parameter set's demand as iec::DERControlName positions, fired once in
    // ServiceDetail. A resumed session skips ServiceDetail and fires none.
    std::function<void(std::uint32_t)> iec_demanded_functions;
    std::function<void(float)> ac_voltage_out_of_range;
    std::function<void(const config::Selection&)> selected;
    std::function<void(const config::SelectionMismatch&)> no_match;
    // [V2G2-846] [V2G2-847] [V2G20-847]
    std::function<void()> power_delivery_start_sent;
    // [V2G2-848] [V2G20-848]: AC PowerDelivery(Stop) written; CP B is due within 250 ms.
    std::function<void()> power_delivery_stop_sent;
    std::function<void(config::Phase)> selection_phase;
    std::function<void()> invalid_sap;
    std::function<void()> session_stop_acknowledged;
};

} // namespace iso15118::ev::feedback

namespace iso15118::ev {

class Feedback {
public:
    explicit Feedback(feedback::Callbacks);

    void connected(const io::Ipv6EndPoint&) const;
    void v2g_message(const V2gMessageType&) const;
    void signal(feedback::Signal) const;
    void ac_voltage_out_of_range(float) const;
    void selected(const config::Selection&) const;
    void no_match(const config::SelectionMismatch&) const;
    void selected_protocol(ProtocolId) const;
    void evse_id(const std::string&) const;
    void dc_evse_present_limits(const feedback::DcMaximumLimits&) const;
    void dc_evse_present_values(float voltage, float current) const;
    void pause_from_charger() const;
    void pnc_contract_installed(const std::string& contract_chain_pem, const std::string& contract_key_pem,
                                const std::string& emaid) const;
    void timed_out() const;
    void stopped() const;
    void power_delivery_start_sent();
    void power_delivery_stop_sent() const;
    void selection_phase(config::Phase phase) const;
    void invalid_sap() const;
    void session_stop_acknowledged() const;
    void power_delivery_stopped() const;
    void welding_detection_failed(float last_voltage_v, int cycles) const;
    void evse_session_info(const d20::EVSESessionInfo&) const;
    void ev_power_ready() const;
    void dc_power_on() const;
    void stop_from_charger() const;
    void ac_limits(const message_20::datatypes::AC_CPDResEnergyTransferMode&) const;
    void ac_bpt_limits(const message_20::datatypes::BPT_AC_CPDResEnergyTransferMode&) const;
    void ac_der_limits(const message_20::datatypes::DER_AC_CPDResEnergyTransferMode&) const;
    void dc_bpt_limits(const message_20::datatypes::BPT_DC_CPDResEnergyTransferMode&) const;
    void ac_evse_max_current(float) const;
    void ac_target_power(const iso15118::d20::AcTargetPower&) const;
    void der_control(const message_20::datatypes::DER_Dynamic_AC_CLResControlMode&) const;
    void der_control_scheduled(const message_20::datatypes::DER_Scheduled_AC_CLResControlMode&) const;
    void der_curves(const message_20::datatypes::DerControl&) const;
    void sae_cpd_limits(const message_20::datatypes::sae::DER_SAE_AC_CPDResEnergyTransferMode&,
                        const d20::der::DerControlProblems&) const;
    void sae_der_control(const message_20::datatypes::sae::DER_Dynamic_AC_CLResControlMode&,
                         const d20::der::DerControlProblems&) const;
    void sae_enabled_modes(std::uint32_t) const;
    void iec_demanded_functions(std::uint32_t) const;

private:
    feedback::Callbacks callbacks;
};

} // namespace iso15118::ev
