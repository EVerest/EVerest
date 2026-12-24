// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#ifndef MAIN_CAR_SIMULATOR_IMPL_HPP
#define MAIN_CAR_SIMULATOR_IMPL_HPP

//
// AUTO GENERATED - MARKED REGIONS WILL BE KEPT
// template version 3
//

#include <generated/interfaces/car_simulator/Implementation.hpp>

#include "../EvManager.hpp"

// ev@75ac1216-19eb-4182-a85c-820f1fc2c091:v1
// insert your custom include headers here
#include "car_simulation.hpp"
#include "command_registry.hpp"
#include <cstdint>
#include <functional>
#include <queue>
// ev@75ac1216-19eb-4182-a85c-820f1fc2c091:v1

namespace module {
namespace main {

struct Conf {};

class car_simulatorImpl : public car_simulatorImplBase {
public:
    car_simulatorImpl() = delete;
    car_simulatorImpl(Everest::ModuleAdapter* ev, const Everest::PtrContainer<EvManager>& mod, Conf& config) :
        car_simulatorImplBase(ev, "main"), mod(mod), config(config){};

    // ev@8ea32d28-373f-4c90-ae5e-b4fcc74e2a61:v1
    // insert your public definitions here
    // ev@8ea32d28-373f-4c90-ae5e-b4fcc74e2a61:v1

protected:
    // command handler functions (virtual)
    virtual void handle_enable(bool& value) override;
    virtual void handle_execute_charging_session(std::string& value) override;

    // ev@d2d1847a-7b88-41dd-ad07-92785f06f5c4:v1
    // insert your protected definitions here
    // ev@d2d1847a-7b88-41dd-ad07-92785f06f5c4:v1

private:
    [[maybe_unused]] const Everest::PtrContainer<EvManager>& mod;
    [[maybe_unused]] const Conf& config;

    virtual void init() override;
    virtual void ready() override;

    // ev@3370e4dd-95f4-47a9-aaec-ea76f34a66c9:v1

    // Where a pass of the simulation loop left the command sequence.
    enum class SequenceProgress {
        Waiting,  // a command blocked and runs again on the next tick
        Finished, // every command ran
        Failed,   // a command failed terminally and the remaining commands were dropped
    };

    friend struct CarSimulatorTestAccess;
    void run();
    void run_simulation_step();
    void handle_modify_charging_session(std::string& value);
    // Replaces the command list unless the vehicle is active on the wire or in a V2G session.
    // Caller holds car_simulation_mutex.
    void execute_charging_session(std::string& value);
    // Reports the generation of the list it ran in `generation`.
    SequenceProgress run_simulation_loop(std::uint64_t& generation);
    void register_all_commands();
    void subscribe_to_variables_on_init();
    // Console session log of the HLC message flow (config.session_logging).
    void log_v2g_message(const types::iso15118::V2gMessages& v2g_messages);
    void setup_ev_parameters();
    void call_ev_board_support_functions();
    void subscribe_to_external_mqtt();
    void reset_car_simulation_defaults();
    // Reset for a vehicle whose pilot is gone: UNPLUGGED, applied to the wire at once.
    void apply_vehicle_unplug();
    // Caller holds car_simulation_mutex.
    void unplug_vehicle_now();
    // Installs a new command list and runs it when it is not empty. Caller holds car_simulation_mutex.
    void update_command_queue(std::string& value);
    void set_execution_active(bool value);
    void cancel_charging_session();

    std::unique_ptr<CommandRegistry> command_registry;

    std::mutex car_simulation_mutex;
    std::unique_ptr<CarSimulation> car_simulation;

    bool enabled{false};
    std::atomic<bool> execution_active{false};
    std::atomic<bool> cancel_charging_session_flag{false};
    std::atomic<bool> plugged_in{false};
    size_t loop_interval_ms{};

    std::queue<SimulationCommand> command_queue;
    // Bumped under car_simulation_mutex whenever a new command list replaces the queue.
    std::uint64_t list_generation{0};

    std::string simulated_already_plugged_in_key;
    std::string simulated_plugged_in_command_key;
    std::string last_commands;
    /// Command the queue is currently parked on; only used to log the wait once.
    std::string last_blocked_command;
    // Test seam: runs in run_simulation_step() between the simulation loop and the list-end handling.
    std::function<void()> after_simulation_loop;
    // ev@3370e4dd-95f4-47a9-aaec-ea76f34a66c9:v1
};

// ev@3d7da0ad-02c2-493d-9920-0bbbd56b9876:v1
// insert other definitions here
// ev@3d7da0ad-02c2-493d-9920-0bbbd56b9876:v1

} // namespace main
} // namespace module

#endif // MAIN_CAR_SIMULATOR_IMPL_HPP
