// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#ifndef EV_DRIVER_SIM_HPP
#define EV_DRIVER_SIM_HPP

//
// AUTO GENERATED - MARKED REGIONS WILL BE KEPT
// template version 7
//

#include "ld-ev.hpp"

// headers for provided interface implementations
#include <generated/interfaces/connector_lock/Implementation.hpp>
#include <generated/interfaces/ev_board_support/Implementation.hpp>

// headers for required interface implementations
#include <generated/interfaces/ev_board_support/Interface.hpp>
#include <generated/interfaces/ev_manager/Interface.hpp>
#include <generated/interfaces/kvs/Interface.hpp>
#include <generated/interfaces/power_supply_DC/Interface.hpp>

// ev@4bf81b14-a215-475c-a1d3-0a484ae48918:v1
#include "main/PilotGate.hpp"
#include "main/ScenarioRunner.hpp"
#include "main/SimulatedInlet.hpp"
#include "main/WorldFaults.hpp"
#include <everest/util/async/monitor.hpp>
#include <everest_api_module_helpers/CommCheckHandler.hpp>
#include <everest_api_types/utilities/Topics.hpp>
#include <mutex>
#include <optional>
#include <thread>
// ev@4bf81b14-a215-475c-a1d3-0a484ae48918:v1

namespace module {

struct Conf {
    int heartbeat_wait_s;
    int cfg_heartbeat_interval_ms;
    int cfg_communication_check_to_s;
    int inlet_lock_confirmation_delay_ms;
    std::string inlet_lock_confirmation_mode;
};

class EvDriverSim : public Everest::ModuleBase {
public:
    EvDriverSim() = delete;
    EvDriverSim(const ModuleInfo& info, Everest::MqttProvider& mqtt_provider,
                std::unique_ptr<ev_board_supportImplBase> p_board_support,
                std::unique_ptr<connector_lockImplBase> p_inlet_lock,
                std::unique_ptr<ev_board_supportIntf> r_ev_board_support,
                std::vector<std::unique_ptr<power_supply_DCIntf>> r_dc_supply,
                std::unique_ptr<ev_managerIntf> r_ev_controller, std::vector<std::unique_ptr<kvsIntf>> r_kvs,
                Conf& config) :
        ModuleBase(info),
        mqtt(mqtt_provider),
        p_board_support(std::move(p_board_support)),
        p_inlet_lock(std::move(p_inlet_lock)),
        r_ev_board_support(std::move(r_ev_board_support)),
        r_dc_supply(std::move(r_dc_supply)),
        r_ev_controller(std::move(r_ev_controller)),
        r_kvs(std::move(r_kvs)),
        config(config){};

    Everest::MqttProvider& mqtt;
    const std::unique_ptr<ev_board_supportImplBase> p_board_support;
    const std::unique_ptr<connector_lockImplBase> p_inlet_lock;
    const std::unique_ptr<ev_board_supportIntf> r_ev_board_support;
    const std::vector<std::unique_ptr<power_supply_DCIntf>> r_dc_supply;
    const std::unique_ptr<ev_managerIntf> r_ev_controller;
    const std::vector<std::unique_ptr<kvsIntf>> r_kvs;
    const Conf& config;

    // ev@1fce4c5e-0ab8-41bb-90f7-14277703d2ac:v1
    void actuate_inlet(bool lock);
    void enable(bool value);
    void set_cp(types::ev_board_support::EvCpState cp);
    void diode_fail(bool value);
    void set_rcd_error(double current_mA);
    ~EvDriverSim();
    // ev@1fce4c5e-0ab8-41bb-90f7-14277703d2ac:v1

protected:
    // ev@4714b2ab-a24f-4b95-ab81-36439e1478de:v1
    // insert your protected definitions here
    // ev@4714b2ab-a24f-4b95-ab81-36439e1478de:v1

private:
    friend class LdEverest;
    void init();
    void ready();
    void shutdown();

    // ev@211cfdbe-f69a-4cd6-a4ec-f8aaa3d1b6c8:v1
    struct State {
        PilotGate gate;
        WorldFaults faults;
        ScenarioRunner scenario;
        SimulatedInlet inlet{std::chrono::milliseconds{0}, false};
        bool abrupt_removal{false};
        bool inlet_error_pending{false};
        // Recorded under the state lock and stored to kvs after it is released.
        std::optional<bool> unstored_plug;
        std::optional<ScenarioRunner::Clock::time_point> next_unwired_voltage_sample;
        std::optional<ScenarioRunner::Clock::time_point> next_deadline() const;
        std::optional<std::string> patch_request_id;
        std::size_t patch_requests{0};
        bool ready{false};
        bool controller_seen{false};
        bool controller_fault{false};
        bool stopping{false};
    };
    everest::lib::util::monitor<State> m_state;
    void publish_inlet(State& state);
    void set_plugged(State& state, bool plugged);
    void store_plugged(bool plugged);
    void flush_plug(everest::lib::util::monitor_handle<State, std::mutex>& state);
    // Orders kvs stores so the last recorded plug state is the one kept.
    std::mutex m_store_mutex;
    bool stored_plug();
    void apply(const PilotGate::Out& out);
    void apply(const WorldFaults::Out& out);
    void command(const std::string& name, const std::string& payload);
    void publish_world_state(const State& state);
    std::optional<std::string> world_command(State& state, const std::string& name, const std::string& payload);
    ScenarioRunner::Actions scenario_actions(State& state);
    void fail_scenario(State& state, const std::string& failure);
    std::thread m_scenario_timer;
    everest::lib::API::Topics m_topics;
    std::vector<Everest::UnsubscribeToken> m_subscriptions;
    std::thread m_startup_watchdog;
    void stop();
    size_t m_heartbeat_id{0};
    // Declared after the members its heartbeat action uses, so it is destroyed,
    // joining its threads, before they are.
    everest::lib::API::CommCheckHandler<ev_board_supportImplBase> m_comm_check{
        "generic/CommunicationFault", "Bridge to implementation connection lost", p_board_support};
    // ev@211cfdbe-f69a-4cd6-a4ec-f8aaa3d1b6c8:v1
};

// ev@087e516b-124c-48df-94fb-109508c7cda9:v1
// insert other definitions here
// ev@087e516b-124c-48df-94fb-109508c7cda9:v1

} // namespace module

#endif // EV_DRIVER_SIM_HPP
