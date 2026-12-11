// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#ifndef YETI_SIMULATOR_HPP
#define YETI_SIMULATOR_HPP

//
// AUTO GENERATED - MARKED REGIONS WILL BE KEPT
// template version 2
//

#include "ld-ev.hpp"

// headers for provided interface implementations
#include <generated/interfaces/ac_rcd/Implementation.hpp>
#include <generated/interfaces/connector_lock/Implementation.hpp>
#include <generated/interfaces/ev_board_support/Implementation.hpp>
#include <generated/interfaces/evse_board_support/Implementation.hpp>
#include <generated/interfaces/powermeter/Implementation.hpp>
#include <generated/interfaces/temperature_sensor/Implementation.hpp>

// ev@4bf81b14-a215-475c-a1d3-0a484ae48918:v1
#include "util/cp_signal.hpp"
#include "util/errors.hpp"
#include "util/state.hpp"
#include <atomic>
// ev@4bf81b14-a215-475c-a1d3-0a484ae48918:v1

namespace module {

struct Conf {
    int connector_id;
    bool reset_powermeter_on_session_start;
    bool dummy_meter_value_send_on_transaction_start;
    std::string dummy_meter_value_blob_start;
    std::string dummy_meter_value_blob_stop;
    double ac_nominal_voltage;
    double ac_nominal_frequency;
    double ac_line_impedance_ohm;
    double measurement_noise_percent;
    double frequency_noise_percent;
    double max_current_A_import;
    double min_current_A_import;
    int caps_min_current_A;
    int caps_max_current_A;
};

class YetiSimulator : public Everest::ModuleBase {
public:
    YetiSimulator() = delete;
    YetiSimulator(const ModuleInfo& info, Everest::MqttProvider& mqtt_provider, Everest::TelemetryProvider& telemetry,
                  std::unique_ptr<powermeterImplBase> p_powermeter,
                  std::unique_ptr<temperature_sensorImplBase> p_temperature_sensor,
                  std::unique_ptr<evse_board_supportImplBase> p_board_support,
                  std::unique_ptr<ev_board_supportImplBase> p_ev_board_support, std::unique_ptr<ac_rcdImplBase> p_rcd,
                  std::unique_ptr<connector_lockImplBase> p_connector_lock, Conf& config) :
        ModuleBase(info),
        mqtt(mqtt_provider),
        telemetry(telemetry),
        p_powermeter(std::move(p_powermeter)),
        p_temperature_sensor(std::move(p_temperature_sensor)),
        p_board_support(std::move(p_board_support)),
        p_ev_board_support(std::move(p_ev_board_support)),
        p_rcd(std::move(p_rcd)),
        p_connector_lock(std::move(p_connector_lock)),
        config(config){};

    Everest::MqttProvider& mqtt;
    Everest::TelemetryProvider& telemetry;
    const std::unique_ptr<powermeterImplBase> p_powermeter;
    const std::unique_ptr<temperature_sensorImplBase> p_temperature_sensor;
    const std::unique_ptr<evse_board_supportImplBase> p_board_support;
    const std::unique_ptr<ev_board_supportImplBase> p_ev_board_support;
    const std::unique_ptr<ac_rcdImplBase> p_rcd;
    const std::unique_ptr<connector_lockImplBase> p_connector_lock;
    const Conf& config;

    // ev@1fce4c5e-0ab8-41bb-90f7-14277703d2ac:v1
    std::unique_ptr<state::ModuleState> module_state;

    void reset_module_state() {
        auto new_state = std::make_unique<state::ModuleState>();
        const auto nominal_voltage = config.ac_nominal_voltage;
        new_state->simdata_setting.voltages.L1 = nominal_voltage;
        new_state->simdata_setting.voltages.L2 = nominal_voltage;
        new_state->simdata_setting.voltages.L3 = nominal_voltage;
        new_state->simulation_data.voltages.L1 = nominal_voltage;
        new_state->simulation_data.voltages.L2 = nominal_voltage;
        new_state->simulation_data.voltages.L3 = nominal_voltage;
        new_state->powermeter_data.vrmsL1 = nominal_voltage;
        new_state->powermeter_data.vrmsL2 = nominal_voltage;
        new_state->powermeter_data.vrmsL3 = nominal_voltage;
        const auto nominal_frequency = config.ac_nominal_frequency;
        new_state->simdata_setting.frequencies.L1 = nominal_frequency;
        new_state->simdata_setting.frequencies.L2 = nominal_frequency;
        new_state->simdata_setting.frequencies.L3 = nominal_frequency;
        new_state->simdata_setting.impedance_ohm = config.ac_line_impedance_ohm;
        new_state->simulation_data.frequencies.L1 = nominal_frequency;
        new_state->simulation_data.frequencies.L2 = nominal_frequency;
        new_state->simulation_data.frequencies.L3 = nominal_frequency;
        new_state->powermeter_data.freqL1 = nominal_frequency;
        new_state->powermeter_data.freqL2 = nominal_frequency;
        new_state->powermeter_data.freqL3 = nominal_frequency;
        module_state = std::move(new_state);
    }

    void request_ev_contactor_feedback() {
        m_ev_contactor_feedback_requested = true;
    }

    void publish_ev_contactor_feedback() {
        const auto cp = module_state->current_state;
        const bool closed = module_state->relais_on;
        if (!closed && !m_reported_ev_contactor_closed && (cp == state::State::STATE_C || cp == state::State::STATE_D))
            return;
        if (m_ev_contactor_feedback_requested.exchange(false) || closed != m_reported_ev_contactor_closed) {
            using Event = types::board_support_common::Event;
            p_ev_board_support->publish_bsp_event({closed ? Event::PowerOn : Event::PowerOff});
            m_reported_ev_contactor_closed = closed;
        }
    }

    void simulation_step();
    void pwm_on(const double dutycycle);
    void cp_state_x1();
    void cp_state_f();
    // ev@1fce4c5e-0ab8-41bb-90f7-14277703d2ac:v1

protected:
    // ev@4714b2ab-a24f-4b95-ab81-36439e1478de:v1
    // insert your protected definitions here
    // ev@4714b2ab-a24f-4b95-ab81-36439e1478de:v1

private:
    friend class LdEverest;
    void init();
    void ready();

    // ev@211cfdbe-f69a-4cd6-a4ec-f8aaa3d1b6c8:v1
    void run_telemetry_slow() const;
    void run_telemetry_fast() const;
    [[noreturn]] void run_simulation(int sleep_time_ms);
    void check_error_rcd();
    void read_from_car();
    void simulation_statemachine();
    void add_noise();
    void simulate_powermeter();
    void publish_ev_board_support() const;
    void publish_powermeter();
    void publish_telemetry();
    void publish_keepalive();
    void drawPower(const double l1, const double l2, const double l3, const double n) const;
    void powerOn();
    void powerOff();
    void reset_powermeter() const;
    [[nodiscard]] types::board_support_common::ProximityPilot read_pp_ampacity() const;

    void publish_event(state::State event);

    std::atomic_bool m_ev_contactor_feedback_requested{false};
    bool m_reported_ev_contactor_closed{false};
    cp_signal::DiodeFaultLatch diode_fault_latch;
    // ev@211cfdbe-f69a-4cd6-a4ec-f8aaa3d1b6c8:v1
};

// ev@087e516b-124c-48df-94fb-109508c7cda9:v1
// insert other definitions here
// ev@087e516b-124c-48df-94fb-109508c7cda9:v1

} // namespace module

#endif // YETI_SIMULATOR_HPP
