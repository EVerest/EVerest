// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#ifndef UTILS_MQTT_ABSTRACTION_IMPL_HPP
#define UTILS_MQTT_ABSTRACTION_IMPL_HPP

#include <cstddef>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>

#include <everest/io/event/fd_event_handler.hpp>
#include <everest/io/event/timer_fd.hpp>
#include <everest/io/mqtt/mqtt_client.hpp>
#include <everest/util/async/monitor.hpp>
#include <everest/util/queue/simple_queue.hpp>
#include <utils/config/mqtt_settings.hpp>
#include <utils/message_handler.hpp>
#include <utils/message_queue.hpp>
#include <utils/mqtt_abstraction.hpp>
#include <utils/thread.hpp>
#include <utils/types.hpp>

namespace Everest {
/// \brief Maximum nesting depth of arrays and objects in a JSON payload.
constexpr std::size_t MAX_JSON_NESTING_DEPTH = 128;

/// \brief Contains a payload and the topic it was received on with additional QOS
struct MessageWithQOS : Message {
    QOS qos;     ///< The Quality of Service level
    bool retain; ///< If the retain flag should be set on publishing this message

    MessageWithQOS(const std::string& topic, const std::string& payload, QOS qos, bool retain);
};

///
/// \brief Contains a C++ abstraction of the everest::io MQTT client and some convenience functionality for using MQTT
/// in EVerest modules
///
class MQTTAbstractionImpl : public MQTTAbstraction {
public:
    MQTTAbstractionImpl(const MQTTSettings& mqtt_settings);

    ~MQTTAbstractionImpl() override;

    MQTTAbstractionImpl(MQTTAbstractionImpl const&) = delete;
    void operator=(MQTTAbstractionImpl const&) = delete;

    bool connect() override;
    void disconnect() override;
    void stop_message_handling() override;
    void publish(const std::string& topic, const nlohmann::json& json) override;
    void publish(const std::string& topic, const nlohmann::json& json, QOS qos, bool retain = false,
                 bool record_retained = true) override;
    void publish(const std::string& topic, const std::string& data) override;
    void publish(const std::string& topic, const std::string& data, QOS qos, bool retain = false,
                 bool record_retained = true) override;
    void subscribe(const std::string& topic) override;
    void subscribe(const std::string& topic, QOS qos) override;
    void unsubscribe(const std::string& topic) override;
    void clear_retained_topics() override;
    bool set_lwt(const std::string& topic, const nlohmann::json& json, QOS qos = QOS::QOS2,
                 bool retain = true) override;
    bool set_lwt(const std::string& topic, const std::string& data, QOS qos = QOS::QOS2, bool retain = true) override;
    nlohmann::json get(const MQTTRequest& request, std::size_t retries = 0) override;
    nlohmann::json get(const std::string& topic, QOS qos, std::size_t retries = 0) override;
    const std::string& get_everest_prefix() const override;
    const std::string& get_external_prefix() const override;
    std::shared_future<void> spawn_main_loop_thread() override;
    std::shared_future<void> get_main_loop_future() override;
    void register_handler(const std::string& topic, std::shared_ptr<TypedHandler> handler, QOS qos) override;
    void unregister_handler(const std::string& topic, const Token& token) override;

    ///
    /// \brief checks if the given \p full_topic matches the given \p wildcard_topic that can contain "+" and "#"
    /// wildcards
    ///
    /// \returns true if the topic matches, false otherwise
    static bool check_topic_matches(const std::string& full_topic, const std::string& wildcard_topic);

private:
    template <class T> using monitor = everest::lib::util::monitor<T>;
    using shared_messages = std::vector<std::shared_ptr<MessageWithQOS>>;
    struct Topics {
        std::unordered_set<std::string> retained_topics;
        std::unordered_set<std::string> subscribed_topics;
    };

    std::atomic_bool mqtt_is_connected;
    std::atomic_bool running;
    std::atomic_bool lwt_set{false};
    MessageHandler message_handler;
    everest::lib::util::simple_queue<Message> message_queue;

    monitor<shared_messages> messages_before_connected;
    monitor<Topics> managed_topics;

    std::shared_future<void> main_loop_future;

    std::string mqtt_server_socket_path;
    std::string mqtt_server_address;
    std::uint16_t mqtt_server_port = 0;
    std::string mqtt_everest_prefix;
    std::string mqtt_external_prefix;

    std::unique_ptr<everest::lib::io::mqtt::mqtt_client> mqtt_client;
    everest::lib::io::event::event_fd disconnect_event;
    everest::lib::io::event::event_fd new_message_event;
    everest::lib::io::event::fd_event_handler ev_handler;

    // This must be destroyed first.
    Thread mqtt_mainloop_thread;

    void on_mqtt_message();
    void on_mqtt_connect();
    void handle_mqtt_message(const Message& message);

    void on_mqtt_disconnect();
    nlohmann::json get_internal(const MQTTRequest& request);
};
} // namespace Everest

#endif // UTILS_MQTT_ABSTRACTION_IMPL_HPP
