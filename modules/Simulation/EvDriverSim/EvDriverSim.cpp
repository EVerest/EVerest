// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "EvDriverSim.hpp"
#include <algorithm>
#include <date/tz.h>
#include <everest_api_types/ev_controller/codec.hpp>
#include <everest_api_types/ev_driver_sim/codec.hpp>
#include <everest_api_types/evse_board_support/wrapper.hpp>
#include <everest_api_types/generic/codec.hpp>
#include <utility>
#include <variant>

namespace module {
namespace {
using Fault = API_driver::WorldFault;
constexpr auto dc_supply_sample_interval = std::chrono::milliseconds{500};
std::string utc_now() {
    return date::format("%FT%TZ", date::utc_clock::now());
}
const char* inlet_error(Fault fault) {
    return fault == Fault::InletLockFailLock ? "connector_lock/ConnectorLockFailedLock"
                                             : "connector_lock/ConnectorLockFailedUnlock";
}
} // namespace
std::optional<ScenarioRunner::Clock::time_point> EvDriverSim::State::next_deadline() const {
    if (inlet_error_pending) {
        return ScenarioRunner::Clock::time_point{};
    }
    auto deadline = next_unwired_voltage_sample;
    for (const auto candidate : {inlet.deadline(), scenario.next_deadline(), heartbeat_deadline}) {
        if (candidate && (!deadline || *candidate < *deadline)) {
            deadline = candidate;
        }
    }
    return deadline;
}

static std::string plugged_key(std::string module_id) {
    std::replace(module_id.begin(), module_id.end(), '-', '_');
    return "ev_driver_sim." + module_id + ".plugged";
}

void EvDriverSim::store_plugged(bool plugged) {
    if (r_kvs.empty()) {
        return;
    }
    try {
        r_kvs.front()->call_store(plugged_key(info.id), plugged);
    } catch (const std::exception& e) {
        EVLOG_warning << "EvDriverSim plug state not stored: " << e.what();
    } catch (...) {
        EVLOG_warning << "EvDriverSim plug state not stored";
    }
}

bool EvDriverSim::stored_plug() {
    if (r_kvs.empty()) {
        return false;
    }
    try {
        const auto value = r_kvs.front()->call_load(plugged_key(info.id));
        if (const auto* plugged = std::get_if<bool>(&value)) {
            return *plugged;
        }
        if (!std::holds_alternative<std::nullptr_t>(value)) {
            EVLOG_warning << "EvDriverSim ignores a stored plug state that is not a boolean";
        }
    } catch (const std::exception& e) {
        EVLOG_warning << "EvDriverSim plug state not loaded: " << e.what();
    } catch (...) {
        EVLOG_warning << "EvDriverSim plug state not loaded";
    }
    return false;
}

void EvDriverSim::set_plugged(State& state, bool plugged) {
    if (plugged && r_dc_supply.empty()) {
        state.next_unwired_voltage_sample = ScenarioRunner::Clock::now() + dc_supply_sample_interval;
    } else {
        state.next_unwired_voltage_sample.reset();
    }
    m_state.notify_all();
    apply(plugged ? state.gate.plug() : state.gate.unplug());
    state.unstored_plug = plugged;
}

void EvDriverSim::flush_plug(everest::lib::util::monitor_handle<State, std::mutex>& state) {
    if (!state->unstored_plug) {
        return;
    }
    state.unlock();
    {
        const std::lock_guard store(m_store_mutex);
        if (const auto plugged = std::exchange(m_state.handle()->unstored_plug, std::nullopt)) {
            store_plugged(*plugged);
        }
    }
    state.lock();
}

void EvDriverSim::actuate_inlet(bool lock) {
    auto state = m_state.handle();
    if (state->stopping || !state->gate.passed()) {
        return;
    }
    if (state->faults.active() == (lock ? Fault::InletLockFailLock : Fault::InletLockFailUnlock)) {
        state->inlet.failed();
        state->inlet_error_pending = true;
    } else {
        state->inlet.actuate(lock);
    }
    m_state.notify_all();
    if (state->ready) {
        publish_world_state(*state);
    }
}

void EvDriverSim::on_deadline(State& state) {
    if (std::exchange(state.inlet_error_pending, false)) {
        const auto type = inlet_error(state.faults.active().value());
        p_inlet_lock->raise_error(p_inlet_lock->error_factory->create_error(
            type, "", "Simulated inlet actuator failure", Everest::error::Severity::High));
    }
    const auto now = ScenarioRunner::Clock::now();
    if (state.heartbeat_deadline && now >= *state.heartbeat_deadline) {
        state.heartbeat_deadline.reset();
        state.controller_fault = true;
        p_board_support->raise_error(p_board_support->error_factory->create_error(
            "generic/CommunicationFault", "EvControllerHeartbeat",
            "No heartbeat from EvController '" + r_ev_controller->module_id + "'", Everest::error::Severity::High));
    }
    if (state.next_unwired_voltage_sample && now >= *state.next_unwired_voltage_sample) {
        state.next_unwired_voltage_sample = now + dc_supply_sample_interval;
        p_board_support->publish_inlet_voltage({0.F, utc_now(), types::ev_board_support::InletCircuit::DC});
    }
    if (state.inlet.publish_due([this](auto raw) { p_inlet_lock->publish_lock_state(raw); })) {
        publish_world_state(state);
    }
}

void EvDriverSim::init() {
    {
        auto state = m_state.handle();
        state->inlet = SimulatedInlet{std::chrono::milliseconds{config.inlet_lock_confirmation_delay_ms}};
    }
    invoke_init(*p_board_support);
    invoke_init(*p_inlet_lock);
    m_topics.setup(info.id, "ev_driver_sim", 1);
    const auto heartbeat = "everest_api/1/ev_controller/" + r_ev_controller->module_id + "/e2m/heartbeat";
    m_subscriptions.push_back(mqtt.subscribe(heartbeat, [this](const std::string&) {
        auto state = m_state.handle();
        state->controller_seen = true;
        state->heartbeat_deadline = ScenarioRunner::Clock::now() + std::chrono::seconds(config.heartbeat_timeout_s);
        if (state->controller_fault) {
            p_board_support->clear_error("generic/CommunicationFault", "EvControllerHeartbeat");
            state->controller_fault = false;
        }
        m_state.notify_all();
    }));
    const auto command_ack = "everest_api/1/ev_controller/" + r_ev_controller->module_id + "/e2m/command_ack";
    m_subscriptions.push_back(mqtt.subscribe(command_ack, [this](const std::string& payload) {
        auto state = m_state.handle();
        if (!state->ready || state->stopping) {
            return;
        }
        try {
            namespace car = everest::lib::API::V1_0::types::ev_controller;
            car::CommandAck ack{};
            if (!car::adl_deserialize(payload, ack) || ack.command != "patch_car" ||
                ack.request_id != state->patch_request_id) {
                return;
            }
            const auto rejection = ack.status == car::CommandAckStatus::Rejected
                                       ? std::make_optional(ack.reason.value_or("EvController rejected patch_car"))
                                       : std::nullopt;
            state->scenario.configuration_ack(rejection, scenario_actions(*state));
        } catch (const std::exception& e) {
            fail_scenario(*state, e.what());
        } catch (...) {
            fail_scenario(*state, "unknown exception in configuration acknowledgement");
        }
        m_state.notify_all();
        flush_plug(state);
    }));
    r_ev_board_support->subscribe_bsp_event([this](const auto& event) {
        auto state = m_state.handle();
        if (state->ready) {
            state->faults.on_board_event(event);
            apply(state->gate.on_board_event(event));
        }
    });
    r_ev_board_support->subscribe_bsp_measurement([this](const auto& measurement) {
        auto state = m_state.handle();
        if (state->ready && state->gate.passed()) {
            p_board_support->publish_bsp_measurement(measurement);
            apply(state->faults.on_board_measurement());
        }
    });
    for (const auto& supply : r_dc_supply) {
        supply->subscribe_voltage_current([this](const auto& reading) {
            auto state = m_state.handle();
            // power_supply_DC carries no acquisition time, so the sample is stamped on receipt.
            if (state->ready && state->gate.passed())
                p_board_support->publish_inlet_voltage(
                    {reading.voltage_V, utc_now(), types::ev_board_support::InletCircuit::DC});
        });
    }
    r_ev_board_support->subscribe_ev_info([this](const auto& info) {
        auto state = m_state.handle();
        if (state->ready && state->gate.passed()) {
            p_board_support->publish_ev_info(info);
        }
    });
}

void EvDriverSim::ready() {
    invoke_ready(*p_board_support);
    invoke_ready(*p_inlet_lock);
    const auto stored = stored_plug();
    auto state = m_state.handle();
    apply(state->gate.unplug());
    if (stored) {
        set_plugged(*state, true);
        flush_plug(state);
    }
    state->ready = true;
    state->heartbeat_deadline = ScenarioRunner::Clock::now() + std::chrono::seconds(config.heartbeat_timeout_s);
    state->inlet.start();
    if (config.inlet_lock_confirmation_delay_ms == 0 && state->inlet.deadline()) {
        on_deadline(*state);
    } else {
        publish_world_state(*state);
    }
    for (const std::string name :
         {"plug", "unplug", "inject_fault", "clear_fault", "run_scenario", "communication_check"}) {
        m_subscriptions.push_back(mqtt.subscribe(m_topics.extern_to_everest(name), [this, name](const auto& payload) {
            try {
                command(name, payload);
            } catch (const std::exception& e) {
                EVLOG_error << "EvDriverSim " << name << " command_ack publish failed: " << e.what();
            } catch (...) {
                EVLOG_error << "EvDriverSim " << name << " command_ack publish failed: unknown exception";
            }
        }));
    }
    m_scenario_timer = std::thread([this] {
        auto state = m_state.handle();
        while (!state->stopping) {
            const auto deadline = state->next_deadline();
            if (!deadline) {
                state.wait([&] { return state->stopping || state->next_deadline().has_value(); });
            } else if (!state.wait_until(*deadline,
                                         [&] { return state->stopping || state->next_deadline() != deadline; })) {
                try {
                    on_deadline(*state);
                } catch (const std::exception& e) {
                    EVLOG_error << "EvDriverSim inlet feedback failed: " << e.what();
                } catch (...) {
                    EVLOG_error << "EvDriverSim inlet feedback failed with an unknown exception";
                }
                try {
                    state->scenario.on_timer(scenario_actions(*state));
                } catch (const std::exception& e) {
                    fail_scenario(*state, e.what());
                } catch (...) {
                    fail_scenario(*state, "unknown exception in scenario timer");
                }
                flush_plug(state);
            }
        }
    });
    m_comm_check.start(config.cfg_communication_check_to_s);
    m_comm_check.heartbeat(config.cfg_heartbeat_interval_ms, [this] {
        try {
            mqtt.publish(m_topics.everest_to_extern("heartbeat"),
                         everest::lib::API::V1_0::types::generic::serialize(m_heartbeat_id++));
            return true;
        } catch (const std::exception& e) {
            EVLOG_error << "EvDriverSim heartbeat failed: " << e.what();
        } catch (...) {
            EVLOG_error << "EvDriverSim heartbeat failed";
        }
        return false;
    });
}

EvDriverSim::~EvDriverSim() {
    stop();
}

void EvDriverSim::stop() {
    {
        auto state = m_state.handle();
        state->stopping = true;
        state->ready = false;
    }
    m_state.notify_all();
    if (m_scenario_timer.joinable()) {
        m_scenario_timer.join();
    }
    for (auto& unsubscribe : m_subscriptions) {
        if (unsubscribe) {
            unsubscribe();
        }
    }
    m_subscriptions.clear();
}

void EvDriverSim::publish_world_state(const State& state) {
    API_driver::WorldState world{
        state.gate.passed() ? API_driver::PilotState::Passed : API_driver::PilotState::Withheld,
        state.abrupt_removal ? Fault::AbruptUnplug : state.faults.active(), state.inlet.locked()};
    if (const auto raw = state.inlet.last_feedback()) {
        namespace bsp = everest::lib::API::V1_0::types::evse_board_support;
        world.inlet_lock_state = bsp::to_external_api(*raw);
    }
    mqtt.publish(m_topics.everest_to_extern("world_state"), API_driver::serialize(world));
}

void EvDriverSim::command(const std::string& name, const std::string& payload) {
    auto state = m_state.handle();
    const auto scenario_was_active = state->scenario.active();
    std::optional<std::string> rejection;
    try {
        if (name == "run_scenario") {
            API_driver::RunScenarioParams params{};
            if (!API_driver::adl_deserialize(payload, params)) {
                rejection = "bad run_scenario payload";
            } else {
                rejection = state->scenario.start(params, state->controller_seen, state->gate.passed(),
                                                  scenario_actions(*state));
                m_state.notify_all();
            }
        } else if (name != "communication_check") {
            rejection = world_command(*state, name, payload);
        } else if (name == "communication_check") {
            bool value = false;
            if (everest::lib::API::V1_0::types::generic::adl_deserialize(payload, value)) {
                m_comm_check.set_value(value);
            } else {
                rejection = "bad communication_check payload";
            }
        }
    } catch (const std::exception& e) {
        EVLOG_error << "EvDriverSim " << name << " failed: " << e.what();
        rejection = e.what();
        if (name == "run_scenario" && !scenario_was_active && state->scenario.active()) {
            fail_scenario(*state, *rejection);
            m_state.notify_all();
        }
    } catch (...) {
        EVLOG_error << "EvDriverSim " << name << " failed";
        rejection = "unknown command failure";
        if (name == "run_scenario" && !scenario_was_active && state->scenario.active()) {
            fail_scenario(*state, *rejection);
            m_state.notify_all();
        }
    }
    flush_plug(state);
    mqtt.publish(m_topics.everest_to_extern("command_ack"),
                 API_driver::serialize(API_driver::CommandAck{
                     name, rejection ? API_driver::CommandAckStatus::Rejected : API_driver::CommandAckStatus::Accepted,
                     rejection}));
}

std::optional<std::string> EvDriverSim::world_command(State& state, const std::string& name,
                                                      const std::string& payload) {
    const auto passed = state.gate.passed();
    const auto fault = state.faults.active();
    std::optional<std::string> rejection;
    const bool abrupt_before = state.abrupt_removal;
    const auto args = payload.empty() || payload == "null" ? std::string_view("{}") : std::string_view(payload);
    if (name == "plug") {
        if (state.gate.passed()) {
            rejection = "already plugged";
        } else {
            state.abrupt_removal = false;
            if (!state.inlet.removable()) {
                state.inlet.start();
            }
            set_plugged(state, true);
        }
    } else if (name == "unplug") {
        const auto params = API_driver::try_deserialize<API_driver::UnplugParams>(args);
        if (!params) {
            return "bad unplug payload";
        }
        if (!state.gate.passed()) {
            rejection = "already unplugged";
        } else if (!params->abrupt.value_or(false) && !state.inlet.removable()) {
            rejection = "connector_locked";
        } else {
            if (params->abrupt.value_or(false)) {
                state.abrupt_removal = true;
                state.inlet.removed();
            }
            state.faults.unplug();
            set_plugged(state, false);
        }
    } else if (name == "clear_fault") {
        const auto params = API_driver::try_deserialize<API_driver::ClearFaultParams>(args);
        if (!params) {
            return "bad clear_fault payload";
        }
        if (params->type && API_driver::world_fault(*params->type) != fault) {
            return {};
        }
        if (fault == Fault::InletLockFailLock || fault == Fault::InletLockFailUnlock) {
            if (state.inlet_error_pending) {
                on_deadline(state);
            }
            p_inlet_lock->clear_error(inlet_error(*fault));
            m_state.notify_all();
        } else if (fault == Fault::InletLockNoFeedback) {
            state.inlet.feedback(true);
            m_state.notify_all();
        }
        state.abrupt_removal = false;
        apply(state.faults.clear());
    } else if (name == "inject_fault") {
        API_driver::InjectFaultParams params{};
        if (!API_driver::adl_deserialize(payload, params)) {
            rejection = "bad inject_fault payload";
        } else {
            const auto out = state.faults.inject(params, state.gate.passed());
            rejection = out.rejection;
            apply(out);
            if (!rejection && params.type == Fault::InletLockNoFeedback) {
                state.inlet.feedback(false);
            }
        }
    }

    if (passed != state.gate.passed() || fault != state.faults.active() || abrupt_before != state.abrupt_removal) {
        publish_world_state(state);
    }
    return rejection;
}

void EvDriverSim::fail_scenario(State& state, const std::string& failure) {
    const auto step = state.scenario.current_step();
    auto reason = "scenario step " + step + " for EvController '" + r_ev_controller->module_id + "' failed: " + failure;
    if (step == "plug" || step == "inject_fault" || step == "clear_fault") {
        reason += "; world state may be partially applied";
    }
    EVLOG_error << "EvDriverSim " << reason;
    try {
        state.scenario.reject(reason, scenario_actions(state));
    } catch (const std::exception& e) {
        EVLOG_error << "EvDriverSim could not publish scenario rejection: " << reason << "; " << e.what();
    } catch (...) {
        EVLOG_error << "EvDriverSim could not publish scenario rejection: " << reason << "; unknown exception";
    }
}

ScenarioRunner::Actions EvDriverSim::scenario_actions(State& state) {
    return {[this, &state](const std::string& name, const std::string& payload) -> std::optional<std::string> {
                if (name == "plug" || name == "inject_fault" || name == "clear_fault") {
                    return world_command(state, name, payload);
                } else if (name == "patch_car") {
                    const auto sent_at = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch());
                    state.patch_request_id =
                        info.id + "-" + std::to_string(sent_at.count()) + "-" + std::to_string(++state.patch_requests);
                    auto patch = nlohmann::json::parse(payload);
                    patch["request_id"] = *state.patch_request_id;
                    mqtt.publish("everest_api/1/ev_controller/" + r_ev_controller->module_id + "/m2e/" + name,
                                 patch.dump());
                } else {
                    mqtt.publish("everest_api/1/ev_controller/" + r_ev_controller->module_id + "/m2e/" + name, payload);
                }
                return std::nullopt;
            },
            [this](const API_driver::ScenarioEvent& event) {
                mqtt.publish(m_topics.everest_to_extern("scenario_event"), API_driver::serialize(event));
            }};
}

void EvDriverSim::apply(const WorldFaults::Out& out) {
    if (out.diode_fail) {
        r_ev_board_support->call_diode_fail(*out.diode_fail);
    }
    if (out.rcd_mA) {
        r_ev_board_support->call_set_rcd_error(*out.rcd_mA);
    }
    if (out.to_board_cp) {
        r_ev_board_support->call_set_cp_state(*out.to_board_cp);
    }
}

void EvDriverSim::apply(const PilotGate::Out& out) {
    if (out.to_board_cp) {
        r_ev_board_support->call_set_cp_state(*out.to_board_cp);
    }
    for (const auto& event : out.to_car_events) {
        p_board_support->publish_bsp_event(event);
    }
}

void EvDriverSim::enable(bool value) {
    auto state = m_state.handle();
    r_ev_board_support->call_enable(value);
    if (!value) {
        apply(state->faults.reapply());
        apply(state->gate.on_board_reset());
    }
}

void EvDriverSim::set_cp(types::ev_board_support::EvCpState cp) {
    auto state = m_state.handle();
    apply(state->gate.on_car_set_cp(state->faults.on_car_set_cp(cp)));
}

void EvDriverSim::diode_fail(bool value) {
    auto state = m_state.handle();
    apply(state->faults.on_car_diode_fail(value));
}

void EvDriverSim::set_rcd_error(double current_mA) {
    auto state = m_state.handle();
    apply(state->faults.on_car_set_rcd_error(current_mA));
}

void EvDriverSim::shutdown() {
    stop();
    invoke_shutdown(*p_inlet_lock);
    invoke_shutdown(*p_board_support);
}

} // namespace module
