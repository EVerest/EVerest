// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <catch2/catch_test_macros.hpp>

#include <framework/everest.hpp>
#include <tests/mock_mqtt_abstraction.hpp>
#include <utils/config.hpp>
#include <utils/exceptions.hpp>

#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <thread>

using json = nlohmann::json;
using namespace std::chrono_literals;

namespace {

// Well below the command timeout.
constexpr auto PROMPT = 500ms;

json serialized_config() {
    const json interface = {
        {"cmds", {{"get_value", {{"arguments", json::object()}, {"result", {{"type", "integer"}}}}}}},
        {"vars", json::object()},
        {"errors", json::object()}};
    const json manifest = {{"provides", {{"main", {{"interface", "test_if"}}}}},
                           {"requires", {{"r", {{"interface", "test_if"}}}}}};
    return {
        {"module_config",
         {{"standalone", false},
          {"module_name", "TestModule"},
          {"module_id", "test_module"},
          {"configuration_parameters", json::object()},
          {"telemetry_enabled", false},
          {"connections",
           {{"r", {{{"module_id", "test_module"}, {"implementation_id", "main"}, {"requirement", {{"id", "r"}}}}}}}},
          {"mapping", nullptr}}},
        {"manifests", {{"TestModule", manifest}}},
        {"interface_definitions", {{"test_if", interface}}},
        {"module_names", {{"test_module", "TestModule"}}}};
}

/// Tells the test when a command call has published its request, which is the last step before it waits.
class SignallingMqtt : public Everest::tests::MockMQTTAbstraction {
public:
    void publish(const std::string& topic, const json& data, Everest::QOS qos, bool retain = false,
                 bool record_retained = true) override {
        MockMQTTAbstraction::publish(topic, data, qos, retain, record_retained);
        if (topic.find("/cmd/get_value") != std::string::npos and topic.find("/response/") == std::string::npos) {
            cmd_request.set_value(data);
        }
    }

    std::promise<json> cmd_request;
};

enum class Outcome {
    Returned,
    Shutdown,
    OtherError,
};

class EverestFixture {
public:
    EverestFixture() :
        mqtt(std::make_shared<SignallingMqtt>()),
        config(Everest::MQTTSettings{}, serialized_config()),
        everest(std::make_unique<Everest::Everest>("test_module", config, false, mqtt, "telemetry/", false)) {
    }

    ~EverestFixture() {
        // never leave the caller in a call on an object that is gone
        everest.reset();
        if (caller.joinable()) {
            caller.join();
        }
    }

    /// Calls the command from a thread of its own, as a module does, and returns once the call waits for its result.
    json call_from_module_thread() {
        auto request = mqtt->cmd_request.get_future();
        caller = std::thread([this] {
            try {
                result = everest->call_cmd({"r", 0}, "get_value", json::object());
                outcome.set_value(Outcome::Returned);
            } catch (const Everest::Shutdown&) {
                outcome.set_value(Outcome::Shutdown);
            } catch (...) {
                outcome.set_value(Outcome::OtherError);
            }
        });
        REQUIRE(request.wait_for(5s) == std::future_status::ready);
        return request.get();
    }

    void deliver(const std::string& topic_suffix, const json& data) {
        std::shared_ptr<TypedHandler> handler;
        std::string handler_topic;
        for (const auto& [topic, registered] : mqtt->registered_handlers()) {
            if (topic.size() >= topic_suffix.size() and
                topic.compare(topic.size() - topic_suffix.size(), topic_suffix.size(), topic_suffix) == 0) {
                handler = registered;
                handler_topic = topic;
                break;
            }
        }
        REQUIRE(handler);
        (*handler->handler)(handler_topic, data);
    }

    bool response_handler_registered() const {
        for (const auto& [topic, handler] : mqtt->registered_handlers()) {
            if (topic.find("/cmd/get_value/response/") != std::string::npos) {
                return true;
            }
        }
        return false;
    }

    std::shared_ptr<SignallingMqtt> mqtt;
    Everest::Config config;
    std::unique_ptr<Everest::Everest> everest;
    std::thread caller;
    json result;
    std::promise<Outcome> outcome;
};

} // namespace

TEST_CASE("A pending command call returns the result that arrives", "[everest][cmd_shutdown]") {
    EverestFixture fixture;
    auto outcome = fixture.outcome.get_future();
    const auto request = fixture.call_from_module_thread();

    fixture.deliver("/cmd/get_value/response/test_module", {{"id", request.at("data").at("id")}, {"retval", 42}});

    REQUIRE(outcome.wait_for(PROMPT) == std::future_status::ready);
    CHECK(outcome.get() == Outcome::Returned);
    fixture.caller.join();
    CHECK(fixture.result == 42);
}

TEST_CASE("A pending command call ends with Shutdown as soon as the shutdown is processed", "[everest][cmd_shutdown]") {
    EverestFixture fixture;
    auto outcome = fixture.outcome.get_future();
    fixture.call_from_module_thread();

    fixture.deliver("shutdown", json::object());

    REQUIRE(outcome.wait_for(PROMPT) == std::future_status::ready);
    CHECK(outcome.get() == Outcome::Shutdown);
}

TEST_CASE("The destructor ends a pending command call of a module thread and waits for it", "[everest][cmd_shutdown]") {
    EverestFixture fixture;
    auto outcome = fixture.outcome.get_future();
    fixture.call_from_module_thread();
    REQUIRE(fixture.response_handler_registered());

    fixture.everest.reset();

    // The call unregisters its response handler while it unwinds. That has happened once the destructor returns,
    // so the call no longer uses the destroyed object.
    CHECK_FALSE(fixture.response_handler_registered());
    REQUIRE(outcome.wait_for(PROMPT) == std::future_status::ready);
    CHECK(outcome.get() == Outcome::Shutdown);
}
