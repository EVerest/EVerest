// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <everest/logging.hpp>
#include <everest/util/async/thread_pool.hpp>
#include <utils/mqtt_config_service.hpp>

#include <everest_api_module_helpers/CommCheckHandler.hpp>
#include <everest_api_module_helpers/ValidatingMqttProxy.hpp>
#include <everest_api_types/entrypoint/API.hpp>
#include <everest_api_types/generic/codec.hpp>
#include <everest_api_types/utilities/MqttProviderInterface.hpp>
#include <everest_api_types/utilities/Topics.hpp>
#include <everest_api_types/utilities/codec.hpp>
#include <everest_api_types/utilities/request_reply.hpp>

namespace everest::lib::API {

inline constexpr std::string_view bridge_connection_lost_message{"Bridge to implementation connection lost"};

class ApiHelper {
public:
    using ParseAndPublishFtor = std::function<bool(std::string const&)>;

    ApiHelper(const ModuleInfo& info_, Mqtt::MqttProviderInterface& mqtt_provider_,
              std::map<std::string, size_t> implemented_apis_,
              std::shared_ptr<Everest::config::ConfigServiceClient> config_service_client_) :
        info(info_),
        mqtt(mqtt_provider_),
        implemented_apis(std::move(implemented_apis_)),
        config_service_client(std::move(config_service_client_)) {
    }
    ~ApiHelper();
    ApiHelper(ApiHelper const&) = delete;
    ApiHelper& operator=(ApiHelper const&) = delete;

    const ModuleInfo& info;
    Mqtt::MqttProviderInterface& mqtt;

    const Topics& get_topics() const;

    // Initialization helpers (called from module::init())
    void init(V1_0::types::entrypoint::CommunicationParameters const& comm_parameters);

    void publish_ready_beacon();

    // Topic subscription helpers
    void subscribe_api_topic(std::string const& topic, ParseAndPublishFtor parse_and_publish);
    void subscribe_entrypoint_var(std::string const& var, ParseAndPublishFtor parse_and_publish);

    // Requests of the client, the counterpart of AsyncApiRequestReply for the direction client -> EVerest.
    //
    // A handler subscribed with subscribe_api_topic runs on the one thread that receives all external MQTT
    // messages of the module. While it waits for another module, no other message of the client is handled,
    // including the communication check and the replies of the client. A request handler runs on the one
    // request worker of the module instead: the requests are still executed one after the other in the order
    // they arrived, but the receiving thread stays free for everything else.
    //
    // Subscribe from init() or ready() of the module. A request handler must only use the requirements and
    // implementations of the module and members declared before the helper. The module has to call
    // stop_requests() from its shutdown().

    // The request is {"headers": {"replyTo": ...}, "payload": ...}. handler(payload) executes it and returns
    // the reply as std::string or bool, or void for a request without reply. Leave PayloadT out for a request
    // without payload: handler() is called then. The reply is published only if the request names a replyTo.
    template <class PayloadT = void, class HandlerT>
    void subscribe_api_request(std::string const& topic, HandlerT handler) {
        subscribe_api_request_topic(topic, [this, handler = std::move(handler)](std::string const& data) {
            std::optional<std::string> reply_to;
            if constexpr (std::is_void_v<PayloadT>) {
                if (not deserialize_request(data, reply_to)) {
                    return false;
                }
                execute_and_reply(reply_to, handler);
            } else {
                PayloadT payload{};
                if (not deserialize_request(data, reply_to, payload)) {
                    return false;
                }
                execute_and_reply(reply_to, [&handler, &payload] { return handler(payload); });
            }
            return true;
        });
    }

    // For a request in any other format: like subscribe_api_topic, but parse_and_publish runs on the worker.
    void subscribe_api_request_topic(std::string const& topic, ParseAndPublishFtor parse_and_publish);

    // Requests that are queued or arrive from now on are dropped; the one that is being executed is not
    // interrupted. Without this call, requests that are still queued when the framework shuts down would be
    // executed after the framework is gone.
    void stop_requests();

    template <typename CommCheckT> void generate_api_var_communication_check(CommCheckT* comm_check) {
        subscribe_api_topic("communication_check", [comm_check](std::string const& data) {
            bool val = false;
            if (deserialize(data, val)) {
                comm_check->set_value(val);
                return true;
            }
            return false;
        });
    }

    // Returns a callback suitable for r_xxx->subscribe_*(). serialize_fn converts the internal
    // type to its external representation and serializes it; it is supplied by the module
    // because the to_external_api/serialize overloads are only visible there.
    // If deprecation_notice is set, it is logged as a warning whenever the var is requested via <var>/get.
    template <typename SerializeFn>
    auto forward_and_cache_api_var(std::string const& var, bool latch_value, SerializeFn serialize_fn,
                                   std::optional<std::string> deprecation_notice = std::nullopt) {
        auto topic = topics.everest_to_extern(var);
        if (latch_value) {
            subscribe_latched_value_request(var, topic, std::move(deprecation_notice));
        }
        return [this, topic = std::move(topic), serialize_fn = std::move(serialize_fn), latch_value](auto const& val) {
            try {
                publish_and_cache_variable(topic, serialize_fn(val), latch_value);
            } catch (const std::exception& e) {
                log_forward_api_var_error(topic, e.what());
            } catch (...) {
                log_forward_api_var_error(topic, nullptr);
            }
        };
    }

    // Publishes (and, if latched, caches) an initial value for an api var before the providing
    // module has published anything. Used to seed variables whose "not yet published" state would
    // otherwise be indistinguishable from an error when queried via <var>/get.
    void publish_initial_api_var(std::string const& var, std::string const& payload, bool latch_value) {
        publish_and_cache_variable(topics.everest_to_extern(var), payload, latch_value);
    }

    template <typename CommCheckT> void setup_heartbeat_generator(CommCheckT* comm_check, int interval_ms) {
        auto topic = topics.everest_to_extern("heartbeat");
        auto action = [this, topic]() {
            using V1_0::types::generic::serialize;
            mqtt.publish(topic, serialize(hb_id++));
            return true;
        };
        comm_check->heartbeat(interval_ms, action);
    }

private:
    template <class ExecuteT> void execute_and_reply(std::optional<std::string> const& reply_to, ExecuteT&& execute) {
        using ReplyT = std::decay_t<std::invoke_result_t<ExecuteT>>;
        if constexpr (std::is_void_v<ReplyT>) {
            execute();
        } else {
            // other types, numbers and pointers for example, would convert to bool and be published as such
            static_assert(std::is_same_v<ReplyT, std::string> or std::is_same_v<ReplyT, bool>,
                          "a request handler returns the reply as std::string or bool, or void");
            mqtt.publish_reply(reply_to, execute());
        }
    }

    void subscribe_latched_value_request(std::string const& var, std::string const& topic,
                                         std::optional<std::string> deprecation_notice);
    void publish_and_cache_variable(std::string const& topic, std::string payload, bool cache_value);
    void log_forward_api_var_error(std::string const& topic, char const* what);
    void subscribe_mqtt_topic(std::string const& topic, ParseAndPublishFtor parse_and_publish);
    void execute_request(std::string const& topic, ParseAndPublishFtor const& parse_and_publish,
                         std::string const& data, std::chrono::steady_clock::time_point queued_at);
    void init_entrypoint_API(V1_0::types::entrypoint::CommunicationParameters const& comm_parameters);
    void init_topics();
    void generate_api_entrypoint_cmd_discover();
    void generate_api_entrypoint_cmd_query_module();

    Topics topics;
    std::map<std::string, std::string> serialized_variables_cache;
    std::mutex serialized_variables_mutex;
    std::atomic<size_t> hb_id{0};
    V1_0::types::entrypoint::ApiDiscoverResponse discover_response{};
    std::map<std::string, V1_0::types::entrypoint::ApiDiscoverResponse> module_query_response{};
    std::map<std::string, size_t> implemented_apis;
    std::atomic<bool> responsible_for_sending_ready_beacon{false};
    std::shared_ptr<Everest::config::ConfigServiceClient> config_service_client;
    std::atomic<bool> requests_stopped{false};
    std::atomic<std::size_t> queued_requests{0};
    // only used by the request worker
    std::chrono::steady_clock::time_point last_request_wait_warning{};
    // Executes the requests of the client; created with the first request subscription. Declared last: its
    // thread is joined before the other members of this helper are destroyed.
    std::unique_ptr<util::thread_pool> request_worker;
};

} // namespace everest::lib::API
