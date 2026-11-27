// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#ifndef UTILS_TYPES_HPP
#define UTILS_TYPES_HPP

#include <cstddef>
#include <filesystem>
#include <fmt/format.h>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

#include <utils/config/types.hpp>

using json = nlohmann::json;
using Value = json;
using Parameters = json;
using Result = std::optional<json>;
using JsonCommand = std::function<json(json)>;
using Command = std::function<Result(const Parameters&)>;
using ArgumentType = std::vector<std::string>;
using Arguments = std::map<std::string, ArgumentType>;
using ReturnType = std::vector<std::string>;
using JsonCallback = std::function<void(json)>;
using ValueCallback = std::function<void(Value)>;
using ConfigMap = std::map<std::string, everest::config::ConfigEntry>;
using ModuleConfigs = std::map<std::string, ConfigMap>;
using Array = json::array_t;
using Object = json::object_t;
// TODO (aw): can we pass the handler arguments by const ref?
using Handler = std::function<void(const std::string&, json)>;
using StringHandler = std::function<void(std::string)>;
using StringPairHandler = std::function<void(const std::string& topic, const std::string& data)>;

enum class HandlerType {
    Call,
    Result,
    SubscribeVar,
    SubscribeError,
    ConfigurationRequest,
    ConfigurationResponse,
    ConfigRequest,
    ModuleReady,
    GlobalReady,
    ExternalMQTT,
    Unknown
};

struct TypedHandler {
    std::string name;
    std::string id;
    HandlerType type;
    std::shared_ptr<Handler> handler;

    TypedHandler(const std::string& name_, const std::string& id_, HandlerType type_,
                 std::shared_ptr<Handler> handler_);
    TypedHandler(const std::string& name_, HandlerType type_, std::shared_ptr<Handler> handler_);
    TypedHandler(HandlerType type_, std::shared_ptr<Handler> handler_);
};

using Token = std::shared_ptr<TypedHandler>;

struct ModuleInfo {
    struct Paths {
        std::filesystem::path etc;
        std::filesystem::path libexec;
        std::filesystem::path share;
        std::filesystem::path errors;
    };

    std::string name;
    std::vector<std::string> authors;
    std::string license;
    std::string id;
    Paths paths;
    bool telemetry_enabled = false;
    bool global_errors_enabled = false;
    std::optional<Mapping> mapping;
};

enum class MqttMessageType {
    Var,                   ///< Variable message
    Cmd,                   ///< Command message
    CmdResult,             ///< Command result message
    ExternalMQTT,          ///< External MQTT message
    RaiseError,            ///< Raise error message
    ClearError,            ///< Clear error message
    UpdateError,           ///< Update of an active error
    ConfigurationRequest,  ///< Configuration request (get or set)
    ConfigurationResponse, ///< Configuration response
    Telemetry,             ///< Telemetry message
    Heartbeat,             ///< Heartbeat message
    ModuleReady,           ///< Module ready message
    GlobalReady            ///< Global ready message
};

std::string mqtt_message_type_to_string(MqttMessageType type);
MqttMessageType string_to_mqtt_message_type(std::string_view str);

struct MqttMessagePayload {
    MqttMessageType type; ///< The type of the MQTT message
    json data;            ///< The data of the MQTT message
    MqttMessagePayload() = delete;
    template <typename T, typename = typename std::enable_if<std::is_convertible<T, json>::value>::type>
    MqttMessagePayload(MqttMessageType type_, T&& data_) : type(type_), data(std::forward<T>(data_)) {
    }
};

/// \brief Contains everything that's needed to initialize a requirement in user code
struct RequirementInitializer {
    Requirement requirement;
    Fulfillment fulfillment;
    std::optional<Mapping> mapping;
};

using RequirementInitialization = std::map<std::string, std::vector<RequirementInitializer>>;

struct ImplementationIdentifier {
    ImplementationIdentifier(const std::string& module_id_, const std::string& implementation_id_,
                             std::optional<Mapping> mapping_ = std::nullopt);
    std::string to_string() const;
    std::string module_id;
    std::string implementation_id;
    std::optional<Mapping> mapping;
};
bool operator==(const ImplementationIdentifier& lhs, const ImplementationIdentifier& rhs);
bool operator!=(const ImplementationIdentifier& lhs, const ImplementationIdentifier& rhs);

NLOHMANN_JSON_NAMESPACE_BEGIN
template <> struct adl_serializer<Mapping> {
    static void to_json(json& j, const Mapping& m);
    static Mapping from_json(const json& j);
};
template <> struct adl_serializer<TelemetryConfig> {
    static void to_json(json& j, const TelemetryConfig& t);
    static TelemetryConfig from_json(const json& j);
};
template <> struct adl_serializer<ModuleTierMappings> {
    static void to_json(json& j, const ModuleTierMappings& m);
    static ModuleTierMappings from_json(const json& j);
};
template <> struct adl_serializer<Requirement> {
    static void to_json(json& j, const Requirement& r);
    static Requirement from_json(const json& j);
};

template <> struct adl_serializer<Fulfillment> {
    static void to_json(json& j, const Fulfillment& f);
    static Fulfillment from_json(const json& j);
};

template <> struct adl_serializer<MqttMessagePayload> {
    static void to_json(json& j, const MqttMessagePayload& m);
    static MqttMessagePayload from_json(const json& j);
};

NLOHMANN_JSON_NAMESPACE_END

#define EVCALLBACK(function) [](auto&& PH1) { function(std::forward<decltype(PH1)>(PH1)); }

namespace Everest {
inline constexpr int mqtt_get_config_timeout_ms = 5000;
inline constexpr std::size_t mqtt_get_config_retries = 1;

/// \brief Errors than can happen related to commands
enum class CmdErrorType {
    MessageParsingError,   ///< Parsing of the message to the command handler has failed
    SchemaValidationError, ///< Schema validation of arguments or result has failed
    HandlerException,      ///< An exception was thrown during handling of the command in user code
    CmdTimeout, ///< A timeout happened when calling the command (eg. when the callee doesn't respond to the caller)
    Shutdown,   ///< EVerest is shutting down during a command call
    NotReady    ///< EVerest / the callee is not yet ready but received a command call already from another module
};

struct CmdResultError {
    CmdErrorType event;
    std::string msg;
    std::exception_ptr ex;
};

struct CmdResult {
    std::optional<json> result;
    std::optional<CmdResultError> error;
};

/// \brief MQTT Quality of service
enum class QOS {
    QOS0, ///< At most once delivery
    QOS1, ///< At least once delivery
    QOS2  ///< Exactly once delivery
};

struct MQTTRequest {
    std::string response_topic;
    QOS qos = QOS::QOS2;
    std::chrono::milliseconds timeout = std::chrono::milliseconds(mqtt_get_config_timeout_ms);
    std::optional<std::string> request_topic;
    std::optional<std::string> request_data;
    /// Required with a request_topic: the id that request_data carries and the response repeats. Without it the next
    /// message on response_topic is returned.
    std::optional<std::string> correlation_id;
};
} // namespace Everest

#endif // UTILS_TYPES_HPP
