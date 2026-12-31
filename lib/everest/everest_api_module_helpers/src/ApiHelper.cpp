// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <everest_api_module_helpers/ApiHelper.hpp>

#include <algorithm>
#include <exception>
#include <optional>
#include <sstream>
#include <string_view>
#include <thread>

#include <everest_api_types/entrypoint/codec.hpp>
#include <everest_api_types/generic/string.hpp>
#include <everest_api_types/utilities/request_reply.hpp>

#include <everest/logging.hpp>

namespace {
inline bool ends_with(std::string_view str, std::string_view suffix) {
    return str.size() >= suffix.size() && str.substr(str.size() - suffix.size()) == suffix;
}
} // namespace

namespace everest::lib::API {

namespace {
constexpr std::chrono::seconds request_wait_warning_threshold{5};
constexpr std::chrono::seconds request_wait_warning_interval{10};

void parse_and_publish_guarded(std::string const& topic, ApiHelper::ParseAndPublishFtor const& parse_and_publish,
                               std::string const& data) {
    try {
        if (not parse_and_publish(data)) {
            EVLOG_warning << "Invalid data: Deserialization failed.\n" << topic << "\n" << data;
        }
    } catch (const std::exception& e) {
        EVLOG_warning << "Topic: '" << topic << "' failed with -> " << e.what() << "\n => " << data;
    } catch (...) {
        EVLOG_warning << "Invalid data: Failed to parse JSON or to get data from it.\n" << topic;
    }
}
} // namespace

ApiHelper::~ApiHelper() {
    // the worker is joined when its member is destroyed and then finds nothing left to execute
    stop_requests();
}

void ApiHelper::init(V1_0::types::entrypoint::CommunicationParameters const& comm_parameters) {
    init_entrypoint_API(comm_parameters);
    init_topics();
    generate_api_entrypoint_cmd_query_module();
    generate_api_entrypoint_cmd_discover();
}

void ApiHelper::init_entrypoint_API(V1_0::types::entrypoint::CommunicationParameters const& comm_parameters) {
    EVLOG_warning << "The entrypoint_API (discover, query-modules, ready_beacon) is currently experimental and "
                     "exempt from the EVerest stability guarantees; it may change without further notice";

    const auto& module_configs = config_service_client->get_module_configs();

    const std::string api_module_type_ending = "_API";
    std::vector<std::string> active_api_modules;

    for (const auto& [id, _] : module_configs) {
        // Heuristics for figuring out if this module is an API module: type ends with "_API"
        if (ends_with(id.module_type, "_API")) {
            active_api_modules.push_back(id.module_id);
        }
    }

    std::sort(active_api_modules.begin(), active_api_modules.end());
    if (active_api_modules.size() > 0 && info.id == active_api_modules[0]) {
        // each module will figure out if it happens to be the one with the
        // lowest-ordering alphabetical id if so, it shall be the one which sends
        // out a ready beacon
        responsible_for_sending_ready_beacon = true;
    }

    for (const auto& [api_type, version] : implemented_apis) {
        V1_0::types::entrypoint::ApiParameter api_params;
        api_params.type = api_type;
        api_params.module_id = info.id;
        api_params.version = version;
        api_params.communication_monitoring = comm_parameters;

        discover_response.apis.push_back(api_params);

        if (module_query_response.count(api_type) == 0) {
            module_query_response[api_type] = V1_0::types::entrypoint::ApiDiscoverResponse{};
        }
        module_query_response[api_type].apis.push_back(std::move(api_params));
    }
}

void ApiHelper::init_topics() {
    for (const auto& [api_type, version] : implemented_apis) {
        topics.setup(info.id, api_type, version);
        // Extend here to support multiple api implementations per module
        break;
    }
}

void ApiHelper::generate_api_entrypoint_cmd_discover() {
    subscribe_entrypoint_var("discover", [this](std::string const& data) {
        std::optional<std::string> reply_to;
        if (deserialize_request(data, reply_to)) {
            mqtt.publish_reply(reply_to, V1_0::types::entrypoint::serialize(discover_response));
            return true;
        }
        return false;
    });
}

void ApiHelper::generate_api_entrypoint_cmd_query_module() {
    for (const auto& [api_type, _] : implemented_apis) {
        std::stringstream topic;
        topic << "query-modules/" << api_type;

        subscribe_entrypoint_var(topic.str(), [api_type = api_type, this](std::string const& data) {
            std::optional<std::string> reply_to;
            if (deserialize_request(data, reply_to)) {
                if (module_query_response.count(api_type) > 0) {
                    mqtt.publish_reply(reply_to, V1_0::types::entrypoint::serialize(module_query_response[api_type]));
                }
                return true;
            }
            return false;
        });
    }
}

void ApiHelper::publish_ready_beacon() {
    if (responsible_for_sending_ready_beacon) {
        mqtt.publish(topics.entrypoint("ready_beacon"), std::string{"{}"});
    }
}

void ApiHelper::subscribe_latched_value_request(std::string const& var, std::string const& topic,
                                                std::optional<std::string> deprecation_notice) {
    subscribe_api_topic(
        var + "/get", [this, var, topic, deprecation_notice = std::move(deprecation_notice)](std::string const& data) {
            std::optional<std::string> reply_to;
            if (deserialize_request(data, reply_to)) {
                if (deprecation_notice.has_value()) {
                    EVLOG_warning << "Deprecated request for var '" << var << "': " << deprecation_notice.value();
                }
                std::optional<std::string> payload;
                {
                    std::lock_guard<std::mutex> lock(serialized_variables_mutex);
                    auto it = serialized_variables_cache.find(topic);
                    if (it != serialized_variables_cache.end()) {
                        payload = it->second;
                    }
                }
                if (payload) {
                    mqtt.publish_reply(reply_to, *payload);
                } else {
                    mqtt.publish_reply(reply_to, "null");
                }
                return true;
            }
            return false;
        });
}

void ApiHelper::log_forward_api_var_error(std::string const& topic, char const* what) {
    if (what) {
        EVLOG_warning << "Variable: '" << topic << "' failed with -> " << what;
    } else {
        EVLOG_warning << "Invalid data: Cannot convert internal to external or serialize it.\n" << topic;
    }
}

void ApiHelper::publish_and_cache_variable(std::string const& topic, std::string payload, bool cache_value) {
    mqtt.publish(topic, payload);
    if (cache_value) {
        std::lock_guard<std::mutex> lock(serialized_variables_mutex);
        serialized_variables_cache[topic] = std::move(payload);
    }
}

void ApiHelper::subscribe_entrypoint_var(std::string const& var, ParseAndPublishFtor parse_and_publish) {
    subscribe_mqtt_topic(topics.entrypoint(var), std::move(parse_and_publish));
}

void ApiHelper::subscribe_api_topic(std::string const& topic, ParseAndPublishFtor parse_and_publish) {
    subscribe_mqtt_topic(topics.extern_to_everest(topic), std::move(parse_and_publish));
}

void ApiHelper::subscribe_mqtt_topic(std::string const& topic, ParseAndPublishFtor parse_and_publish) {
    mqtt.subscribe(topic, [topic = topic, f = std::move(parse_and_publish)](std::string const& data) {
        parse_and_publish_guarded(topic, f, data);
    });
}

void ApiHelper::subscribe_api_request_topic(std::string const& topic, ParseAndPublishFtor parse_and_publish) {
    const auto mqtt_topic = topics.extern_to_everest(topic);
    auto handler = std::make_shared<const ParseAndPublishFtor>(std::move(parse_and_publish));
    if (not request_worker) {
        request_worker = std::make_unique<util::thread_pool>(1);
    }
    mqtt.subscribe(mqtt_topic, [this, mqtt_topic, handler](std::string data) {
        if (requests_stopped) {
            return;
        }
        queued_requests++;
        request_worker->run(
            [this, mqtt_topic, handler, data = std::move(data), queued_at = std::chrono::steady_clock::now()] {
                execute_request(mqtt_topic, *handler, data, queued_at);
            });
    });
}

void ApiHelper::execute_request(std::string const& topic, ParseAndPublishFtor const& parse_and_publish,
                                std::string const& data, std::chrono::steady_clock::time_point queued_at) {
    const auto still_queued = --queued_requests;
    if (requests_stopped) {
        return;
    }
    // A request that takes long holds back the ones after it. The client gets no other sign of that.
    const auto now = std::chrono::steady_clock::now();
    if (now - queued_at > request_wait_warning_threshold and
        now - last_request_wait_warning > request_wait_warning_interval) {
        last_request_wait_warning = now;
        EVLOG_warning << "Request on '" << topic << "' waited "
                      << std::chrono::duration_cast<std::chrono::seconds>(now - queued_at).count()
                      << " s for earlier requests of the client, " << still_queued << " more are waiting";
    }
    parse_and_publish_guarded(topic, parse_and_publish, data);
}

void ApiHelper::stop_requests() {
    if (requests_stopped.exchange(true)) {
        return;
    }
    const auto dropped = queued_requests.load();
    if (dropped > 0) {
        EVLOG_info << "Dropping " << dropped << " queued request(s) of the client";
    }
}

const Topics& ApiHelper::get_topics() const {
    return topics;
}

} // namespace everest::lib::API
