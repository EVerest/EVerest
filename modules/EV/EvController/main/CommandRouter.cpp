// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "CommandRouter.hpp"

#include "Events.hpp"

#include <everest/logging.hpp>
#include <everest_api_types/ev_controller/codec.hpp>
#include <everest_api_types/generic/codec.hpp>
#include <everest_api_types/generic/string.hpp>
#include <nlohmann/json.hpp>
#include <utils/error.hpp>

#include <exception>
#include <stdexcept>
#include <string>

namespace module {

namespace {

namespace API_types = ev_API::V1_0::types;
namespace API_generic = API_types::generic;
namespace API_evctl = API_types::ev_controller;

// Local mirror of `ev_board_support_API::make_error_string`; keeps the
// router self-contained instead of pulling in a dependency on a non-library
// helper.
std::string make_error_string(API_generic::Error const& err) {
    return "generic/" + API_generic::trimmed(API_generic::serialize(err.type));
}

} // namespace

std::optional<std::string> request_id_of(const std::string& payload) {
    const auto j = nlohmann::json::parse(payload, nullptr, false);
    if (j.is_object() && j.contains("request_id") && j.at("request_id").is_string()) {
        return j.at("request_id").get<std::string>();
    }
    return std::nullopt;
}

std::vector<Everest::UnsubscribeToken> setup_command_router(EvCtlRuntime& rt, EvController& mod) {
    const auto& topics = mod.get_topics();
    auto& mqtt = mod.mqtt;

    std::vector<Everest::UnsubscribeToken> tokens;
    tokens.reserve(18);

    // An exception escaping a handler would stop the shared MQTT worker.
    auto subscribe = [&](const std::string& var, const auto& handler) {
        const auto topic = topics.extern_to_everest(var);
        tokens.push_back(mqtt.subscribe(topic, [&rt, topic, var, handler](const std::string& payload) {
            try {
                handler(payload);
            } catch (const std::exception& e) {
                EVLOG_error << "Topic: '" << topic << "' (" << var << ") failed -> " << e.what() << " => " << payload;
                if (auto* ctx = rt.ctx_ptr()) {
                    ctx->publish_e2m_command_ack(var, e.what(), request_id_of(payload));
                }
            } catch (...) {
                EVLOG_error << "Topic: '" << topic << "' (" << var << ") failed -> unknown exception => " << payload;
                if (auto* ctx = rt.ctx_ptr()) {
                    ctx->publish_e2m_command_ack(var, "unknown exception", request_id_of(payload));
                }
            }
        }));
    };

    subscribe("enable", [&rt](const std::string& payload) {
        bool v = false;
        if (!API_generic::adl_deserialize(payload, v)) {
            throw std::runtime_error("bad enable payload");
        }
        if (v) {
            rt.enqueue(Event{EnableCmd{}});
        } else {
            rt.enqueue(Event{DisableCmd{}});
        }
    });

    auto sub_void = [&](const std::string& var, const EventPayload& payload) {
        subscribe(var, [&rt, payload](const std::string&) { rt.enqueue(Event{payload}); });
    };
    sub_void("pause_session", PauseSessionCmd{});
    sub_void("resume_session", ResumeSessionCmd{});
    sub_void("reset_car", API_evctl::ResetCar{});
    sub_void("query_state", QueryStateCmd{});
    subscribe("force_unlock", [&rt](const std::string& payload) {
        API_evctl::ForceUnlock p;
        if (!payload.empty() && !API_evctl::adl_deserialize(payload, p)) {
            throw std::runtime_error("bad force_unlock payload");
        }
        rt.enqueue(Event{p});
    });

    subscribe("stop_session", [&rt](const std::string& payload) {
        API_evctl::StopSessionParams p;
        if (!API_evctl::adl_deserialize(payload, p)) {
            throw std::runtime_error("bad stop_session payload");
        }
        rt.enqueue(Event{StopSessionCmd{p.abort}});
    });
    subscribe("set_present_values", [&rt](const std::string& payload) {
        API_evctl::SetPresentValuesParams p;
        if (!API_evctl::adl_deserialize(payload, p)) {
            throw std::runtime_error("bad set_present_values payload");
        }
        rt.enqueue(Event{p});
    });
    subscribe("set_behaviors", [&rt](const std::string& payload) {
        API_evctl::BehaviorsPatch p;
        if (!API_evctl::adl_deserialize(payload, p)) {
            throw std::runtime_error("bad set_behaviors payload");
        }
        rt.enqueue(Event{p});
    });
    subscribe("patch_car", [&rt](const std::string& payload) {
        API_evctl::CarProfilePatch p;
        if (!API_evctl::adl_deserialize(payload, p)) {
            throw std::runtime_error("bad patch_car payload");
        }
        rt.enqueue(Event{p});
    });
    subscribe("set_charging_current", [&rt](const std::string& payload) {
        API_evctl::SetChargingCurrentParams p;
        if (!API_evctl::adl_deserialize(payload, p)) {
            throw std::runtime_error("bad set_charging_current payload");
        }
        rt.enqueue(Event{p});
    });
    subscribe("bcb_toggle", [&rt](const std::string& payload) {
        API_evctl::BcbToggleParams p;
        if (!API_evctl::adl_deserialize(payload, p)) {
            throw std::runtime_error("bad bcb_toggle payload");
        }
        rt.enqueue(Event{p});
    });

    // The loop thread owns error publication, including faults raised by the FSM.
    subscribe("raise_error", [&rt](const std::string& payload) {
        API_generic::Error err;
        if (!API_generic::adl_deserialize(payload, err)) {
            throw std::runtime_error("bad raise_error payload");
        }
        RaiseErrorCmd cmd;
        cmd.type = make_error_string(err);
        cmd.sub_type = err.sub_type.value_or("");
        cmd.message = err.message.value_or("");
        cmd.severity = Everest::error::Severity::High;
        rt.enqueue(Event{cmd});
    });
    subscribe("clear_error", [&rt](const std::string& payload) {
        API_generic::Error err;
        if (!API_generic::adl_deserialize(payload, err)) {
            throw std::runtime_error("bad clear_error payload");
        }
        ClearErrorCmd cmd;
        cmd.type = make_error_string(err);
        cmd.sub_type = err.sub_type;
        rt.enqueue(Event{cmd});
    });

    return tokens;
}

} // namespace module
