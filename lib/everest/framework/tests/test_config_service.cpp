// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <catch2/catch_all.hpp>
#include <set>

#include <everest/database/sqlite/connection.hpp>
#include <everest/database/sqlite/schema_updater.hpp>
#include <framework/runtime.hpp>
#include <tests/helpers.hpp>
#include <tests/mock_mqtt_abstraction.hpp>
#include <utils/config.hpp>
#include <utils/config/config_service_core.hpp>
#include <utils/config/storage_sqlite.hpp>
#include <utils/config_service_interface.hpp>
#include <utils/mqtt_config_service.hpp>

using namespace Everest;
using namespace ::Everest::config;
using namespace ::Everest::tests;

// ─── Minimal ConfigServiceInterface stub for handler tests ───────────────────

struct StubConfigService : ::Everest::config::ConfigServiceInterface {
    SetConfigParameterResult last_set_results;
    everest::config::ModuleConfigurations module_configurations;

    using SetParamCallback =
        std::function<void(const everest::config::ConfigurationParameterIdentifier&, const std::string&)>;
    SetParamCallback set_parameter_callback_;

    StubConfigService() {
        last_set_results.parameter_results.emplace(
            1, SetConfigPerParameterResult{SetConfigParameterResultEnum::Applied, ""});
    }

    std::vector<SlotInfo> list_all_slots() override {
        return {};
    }
    int get_active_slot_id() override {
        return 0;
    }
    int get_next_boot_slot_id() override {
        return 0;
    }
    SetActiveSlotStatus mark_active_slot(int) override {
        return SetActiveSlotStatus::Success;
    }
    DeleteSlotStatus delete_slot(int) override {
        return DeleteSlotStatus::Success;
    }
    DuplicateSlotResult duplicate_slot(int, std::optional<std::string>) override {
        return {};
    }
    LoadFromYamlResult load_from_yaml(const std::string&, std::optional<std::string>,
                                      std::optional<int> slot_id) override {
        return {};
    }
    LoadFromModulesResult load_from_modules(const std::vector<ModuleDefinition>&, std::optional<std::string>,
                                            std::optional<int>) override {
        return {};
    }
    nlohmann::json get_module_manifests() override {
        return nlohmann::json::object();
    }
    bool set_description(int, const std::string&) {
        return true;
    }
    GetConfigurationResult get_configuration_v(int, bool) override {
        return {GetConfigurationStatus::Success, module_configurations};
    }

    SetConfigParameterResult set_config_parameters(int, const std::vector<ConfigParameterUpdate>& update,
                                                   const Origin& origin) override {
        last_set_results.status = SetConfigParameterStatus::Ok;
        SetConfigPerParameterResult set_result{SetConfigParameterResultEnum::Rejected, ""};

        if (update.front().identifier.configuration_parameter_name == "ro_param") {
            set_result.status = SetConfigParameterResultEnum::WillApplyOnRestart;
        } else if (update.front().identifier.configuration_parameter_name == "no_such_param") {
            set_result.status = SetConfigParameterResultEnum::DoesNotExist;
        } else {
            if (set_parameter_callback_) {
                set_parameter_callback_(update.at(0).identifier, update.at(0).value);
            }
            if (update.front().value == "new_value") {
                set_result.status = SetConfigParameterResultEnum::Applied;
            } else if (update.front().value == "bad_value") {
                set_result.status = SetConfigParameterResultEnum::Rejected;
            }
        }
        last_set_results.parameter_results = {set_result};
        return last_set_results;
    }
    GetConfigParametersResult
    get_config_parameters_v(int slot_id,
                            const std::vector<everest::config::ConfigurationParameterIdentifier>& parameters,
                            bool force_read_from_db) override {
        return GetConfigParametersResult{};
    }
    void register_active_slot_update_handler(std::function<void(const ActiveSlotUpdate&)>) override {
    }
    std::function<void()> register_config_update_handler(std::function<void(const ConfigurationUpdate&)>) override {
        return []() {};
    }

    void set_modules_stopped() override {
    }
    void set_modules_running() override {
    }
    void set_modules_starting() override {
    }
    void set_modules_stopping() override {
    }
    void notice_cfg_validation_failed() override {
    }
    void notice_module_restart_triggered() override {
    }
    bool throw_on_get_active_module_configurations{false};

    std::shared_ptr<const everest::config::ModuleConfigurations> get_active_module_configurations() const override {
        if (throw_on_get_active_module_configurations) {
            throw std::runtime_error("stub failure");
        }
        return std::make_shared<const everest::config::ModuleConfigurations>(module_configurations);
    }
};

// ─── JSON helpers ─────────────────────────────────────────────────────────────

static nlohmann::json make_ok_get_response(const std::string& get_type, const nlohmann::json& data) {
    return {{"status", "Ok"}, {"status_info", ""}, {"type", "Get"}, {"response", {{"type", get_type}, {"data", data}}}};
}

static nlohmann::json make_ok_set_response(const std::string& set_status) {
    return {{"status", "Ok"}, {"status_info", ""}, {"type", "Set"}, {"response", {{"status", set_status}}}};
}

static nlohmann::json make_error_response(const std::string& info = "") {
    return {{"status", "Error"}, {"status_info", info}};
}

// ─── ConfigServiceClient ──────────────────────────────────────────────────────

TEST_CASE("ConfigServiceClient::get_module_configs", "[config_service]") {
    const std::string prefix = "everest/";
    const std::string module_id = "my_module";
    const std::map<std::string, std::string, std::less<>> module_names = {{"module_a", "TypeA"}};

    auto mock = std::make_shared<MockMQTTAbstraction>(prefix);
    ConfigServiceClient client(mock, module_id, module_names, everest::config::Access{});

    SECTION("sends request to correct topics") {
        mock->set_get_response(make_ok_get_response("All", {{"module_a", nlohmann::json::object()}}));

        client.get_module_configs();

        REQUIRE(mock->last_get_request().has_value());
        CHECK(mock->last_get_request()->request_topic == prefix + "config/request");
        CHECK(mock->last_get_request()->response_topic == prefix + "modules/" + module_id + "/response");
    }

    SECTION("returns parsed ModuleIdType entries on success") {
        mock->set_get_response(make_ok_get_response("All", {{"module_a", nlohmann::json::object()}}));

        const auto result = client.get_module_configs();

        REQUIRE(result.size() == 1);
        CHECK(result.begin()->first.module_id == "module_a");
        CHECK(result.begin()->first.module_type == "TypeA");
    }

    SECTION("returns empty map on error response") {
        mock->set_get_response(make_error_response("service unavailable"));

        CHECK(client.get_module_configs().empty());
    }

    SECTION("returns empty map when response contains unknown module id") {
        // "unknown" is not in module_names — at() throws, catch block returns {}
        mock->set_get_response(make_ok_get_response("All", {{"unknown", nlohmann::json::object()}}));

        CHECK(client.get_module_configs().empty());
    }
}

TEST_CASE("ConfigServiceClient::get_config_value", "[config_service]") {
    const std::string prefix = "everest/";
    const std::string module_id = "my_module";

    auto mock = std::make_shared<MockMQTTAbstraction>(prefix);
    ConfigServiceClient client(mock, module_id, {}, everest::config::Access{});

    everest::config::ConfigurationParameterIdentifier id;
    id.module_id = "module_a";
    id.configuration_parameter_name = "my_param";

    SECTION("sends request to correct topics") {
        mock->set_get_response(make_ok_get_response("Value", nlohmann::json::object()));

        client.get_config_value(id);

        REQUIRE(mock->last_get_request().has_value());
        CHECK(mock->last_get_request()->request_topic == prefix + "config/request");
        CHECK(mock->last_get_request()->response_topic == prefix + "modules/" + module_id + "/response");
    }

    SECTION("returns Ok status on success") {
        mock->set_get_response(make_ok_get_response("Value", nlohmann::json::object()));

        const auto result = client.get_config_value(id);

        CHECK(result.status == ResponseStatus::Ok);
    }

    SECTION("returns Error status on error response") {
        mock->set_get_response(make_error_response("not found"));

        const auto result = client.get_config_value(id);

        CHECK(result.status == ResponseStatus::Error);
    }
}

TEST_CASE("ConfigServiceClient::set_config_value", "[config_service]") {
    const std::string prefix = "everest/";
    const std::string module_id = "my_module";

    auto mock = std::make_shared<MockMQTTAbstraction>(prefix);
    ConfigServiceClient client(mock, module_id, {}, everest::config::Access{});

    everest::config::ConfigurationParameterIdentifier id;
    id.module_id = "module_a";
    id.configuration_parameter_name = "my_param";

    SECTION("sends request to correct topics") {
        mock->set_get_response(make_ok_set_response("Accepted"));

        client.set_config_value(id, "42");

        REQUIRE(mock->last_get_request().has_value());
        CHECK(mock->last_get_request()->request_topic == prefix + "config/request");
        CHECK(mock->last_get_request()->response_topic == prefix + "modules/" + module_id + "/response");
    }

    SECTION("returns Accepted when module accepts") {
        mock->set_get_response(make_ok_set_response("Accepted"));

        const auto result = client.set_config_value(id, "42");

        CHECK(result.status == ResponseStatus::Ok);
        CHECK(result.set_status == everest::config::SetConfigStatus::Accepted);
    }

    SECTION("returns Rejected when module rejects") {
        mock->set_get_response(make_ok_set_response("Rejected"));

        const auto result = client.set_config_value(id, "bad");

        CHECK(result.status == ResponseStatus::Ok);
        CHECK(result.set_status == everest::config::SetConfigStatus::Rejected);
    }

    SECTION("returns RebootRequired when module signals reboot") {
        mock->set_get_response(make_ok_set_response("RebootRequired"));

        const auto result = client.set_config_value(id, "42");

        CHECK(result.status == ResponseStatus::Ok);
        CHECK(result.set_status == everest::config::SetConfigStatus::RebootRequired);
    }

    SECTION("returns Error status on error response") {
        mock->set_get_response(make_error_response("access denied"));

        const auto result = client.set_config_value(id, "42");

        CHECK(result.status == ResponseStatus::Error);
    }
}

TEST_CASE("ConfigServiceClient correlates every request with its own id", "[config_service]") {
    const std::string prefix = "everest/";
    const std::string module_id = "my_module";
    auto mock = std::make_shared<MockMQTTAbstraction>(prefix);
    ConfigServiceClient client(mock, module_id, {}, everest::config::Access{});
    mock->set_get_response(make_error_response());

    const everest::config::ConfigurationParameterIdentifier identifier{"target_module", "some_param", std::nullopt};
    const std::vector<std::function<void()>> requests = {
        [&] { client.get_module_configs(); },
        [&] { client.get_mappings(); },
        [&] { client.get_config_value(identifier); },
        [&] { client.set_config_value(identifier, "42"); },
    };
    const auto request = GENERATE(0, 1, 2, 3);

    requests.at(request)();
    REQUIRE(mock->last_get_request().has_value());
    const auto first = mock->last_get_request().value();
    requests.at(request)();
    const auto second = mock->last_get_request().value();

    REQUIRE(first.correlation_id.has_value());
    REQUIRE(first.request_data.has_value());
    CHECK(nlohmann::json::parse(first.request_data.value()).at("id") == first.correlation_id.value());
    REQUIRE(second.correlation_id.has_value());
    CHECK(first.correlation_id.value() != second.correlation_id.value());
}

TEST_CASE("Config service Request and Response require an id", "[config_service]") {
    Request request;
    request.type = Type::Get;
    request.request = GetRequest{GetType::All};
    request.origin = "my_module";
    request.id = "abc";

    Response response;
    response.status = ResponseStatus::Error;
    response.id = "abc";

    SECTION("the id survives the round trip") {
        const Request parsed = nlohmann::json(request);
        CHECK(parsed.id == "abc");
        const Response parsed_response = nlohmann::json(response);
        CHECK(parsed_response.id == "abc");
    }

    SECTION("a message without id is rejected") {
        nlohmann::json request_json = request;
        request_json.erase("id");
        CHECK_THROWS(request_json.get<Request>());

        nlohmann::json response_json = response;
        response_json.erase("id");
        CHECK_THROWS(response_json.get<Response>());
    }
}

TEST_CASE("ConfigServiceClient answers set requests of the manager", "[config_service]") {
    const std::string prefix = "everest/";
    auto mock = std::make_shared<MockMQTTAbstraction>(prefix);
    ConfigServiceClient client(mock, "my_module", {}, everest::config::Access{});
    const std::string request_topic = prefix + "modules/my_module/config/set_request";

    std::vector<std::string> applied;
    client.register_config_change_handler("main", "some_param", [&applied](const std::string& value) {
        applied.push_back(value);
        return ConfigChangeResult::Accepted();
    });
    REQUIRE(mock->registered_handlers().count(request_topic) == 1);
    const auto deliver = [&](const nlohmann::json& data) {
        (*mock->registered_handlers().at(request_topic)->handler)(request_topic, data);
    };

    const nlohmann::json set_request = {{"identifier",
                                         {{"module_id", "my_module"},
                                          {"configuration_parameter_name", "some_param"},
                                          {"module_implementation_id", "main"}}},
                                        {"value", "42"}};

    SECTION("the response repeats the id of the request") {
        deliver({{"type", "Set"}, {"origin", ""}, {"request", set_request}, {"id", "forward-1"}});

        CHECK(applied == std::vector<std::string>{"42"});
        REQUIRE(mock->published().size() == 1);
        CHECK(mock->published().front().first == prefix + "modules/my_module/config/set_response");
        const Response response = mock->published().front().second.at("data");
        CHECK(response.id == "forward-1");
        CHECK(std::get<SetResponse>(response.response).status == SetResponseStatus::Accepted);
    }

    SECTION("a request without id is ignored") {
        deliver({{"type", "Set"}, {"origin", ""}, {"request", set_request}});

        CHECK(applied.empty());
        CHECK(mock->published().empty());
    }
}

TEST_CASE("ConfigServiceClient::get_mappings", "[config_service]") {
    const std::string prefix = "everest/";
    const std::string module_id = "my_module";

    auto mock = std::make_shared<MockMQTTAbstraction>(prefix);
    ConfigServiceClient client(mock, module_id, {}, everest::config::Access{});

    SECTION("sends request to correct topics") {
        mock->set_get_response(make_ok_get_response("AllMappings", nlohmann::json::object()));

        client.get_mappings();

        REQUIRE(mock->last_get_request().has_value());
        CHECK(mock->last_get_request()->request_topic == prefix + "config/request");
        CHECK(mock->last_get_request()->response_topic == prefix + "modules/" + module_id + "/response");
    }

    SECTION("returns empty map when data is empty") {
        mock->set_get_response(make_ok_get_response("AllMappings", nlohmann::json::object()));

        CHECK(client.get_mappings().empty());
    }

    SECTION("returns empty map on error response") {
        mock->set_get_response(make_error_response());

        CHECK(client.get_mappings().empty());
    }
}

// ─── MqttConfigServiceHandler ─────────────────────────────────────────────────
//
// Fixture: "config_service_test" directory (created by setup_test_directory in CMakeLists.txt)
//
// Modules:
//   target_module    (TESTCSTarget)    — rw_param (ReadWrite), ro_param (ReadOnly)
//   manager_module   (TESTValidManifest) — has read+write+allow_set_read_only access to target_module
//   restricted_module (TESTValidManifest) — no access to target_module

namespace {

// Parse the Response out of the MqttMessagePayload JSON stored by MockMQTTAbstraction::publish().
// The service publishes: MqttMessagePayload{ConfigurationResponse, response}
// which serializes to: {"msg_type": "ConfigurationResponse", "data": <Response JSON>}
Response parse_published_response(const std::pair<std::string, nlohmann::json>& published_entry) {
    return published_entry.second.at("data").get<Response>();
}

} // namespace

TEST_CASE("MqttConfigServiceHandler", "[config_service]") {
    const std::string prefix = "everest/";
    MockMQTTAbstraction mock(prefix);

    const auto bin_dir = get_bin_dir().string() + "/";
    const auto ms = ManagerSettings(bin_dir + "config_service_test/", bin_dir + "config_service_test/config.yaml");
    auto config = std::make_shared<ManagerConfig>(ms);
    StubConfigService stub_svc;
    stub_svc.module_configurations = config->get_module_configurations();

    MqttConfigServiceHandler service(mock, stub_svc);

    stub_svc.set_parameter_callback_ = [&service](const everest::config::ConfigurationParameterIdentifier& cfg_param_id,
                                                  const std::string& value) {
        service.cmd_set_cfg_param(cfg_param_id, value);
    };

    const std::string config_topic = prefix + "config/request";

    // Convenience: invoke the registered handler with a request JSON
    auto invoke = [&](nlohmann::json req) {
        REQUIRE(mock.registered_handlers().count(config_topic) == 1);
        if (not req.contains("id")) {
            req["id"] = "request-id";
        }
        (*mock.registered_handlers().at(config_topic)->handler)(config_topic, req);
    };

    SECTION("constructor registers handler on config/request topic") {
        CHECK(mock.registered_handlers().count(config_topic) == 1);
    }

    SECTION("handler replies with an error to Get requests from an unknown origin") {
        // Regression: these used to throw inside the handler and produce NO reply at all,
        // leaving the requesting client to block until its timeout.
        const auto get_type =
            GENERATE(std::string("Module"), std::string("Value"), std::string("All"), std::string("AllMappings"));
        nlohmann::json request = {{"type", "Get"}, {"origin", "ghost_module"}, {"request", {{"type", get_type}}}};
        if (get_type == "Value") {
            request["request"]["identifier"] = {{"module_id", "target_module"},
                                                {"configuration_parameter_name", "some_param"}};
        }

        invoke(request);

        REQUIRE(mock.published().size() == 1);
        const auto& [resp_topic, payload] = mock.published().front();
        CHECK(resp_topic == prefix + "modules/ghost_module/response");

        const Response resp = parse_published_response(mock.published().front());
        CHECK(resp.status == ResponseStatus::Error);
        CHECK(resp.status_info == "Unknown origin module: ghost_module");
        // Error responses carry no type/payload (see Response::type documentation).
        CHECK_FALSE(resp.type.has_value());
    }

    SECTION("handler replies with an error when request handling throws") {
        // Regression guard: once the request is parsed the requester is known, so even an
        // unexpected exception must produce an error reply instead of silence.
        stub_svc.throw_on_get_active_module_configurations = true;
        const nlohmann::json request = {
            {"type", "Get"}, {"origin", "target_module"}, {"request", {{"type", "Module"}}}};

        invoke(request);

        REQUIRE(mock.published().size() == 1);
        const auto& [resp_topic, payload] = mock.published().front();
        CHECK(resp_topic == prefix + "modules/target_module/response");

        const Response resp = parse_published_response(mock.published().front());
        CHECK(resp.status == ResponseStatus::Error);
        CHECK(resp.status_info == "Exception during handling of request: stub failure");
        CHECK_FALSE(resp.type.has_value());
    }

    SECTION("handler echoes the request id in its response") {
        const nlohmann::json request = {
            {"type", "Get"}, {"origin", "target_module"}, {"request", {{"type", "Module"}}}, {"id", "request-1"}};

        invoke(request);

        REQUIRE(mock.published().size() == 1);
        const Response resp = parse_published_response(mock.published().front());
        CHECK(resp.status == ResponseStatus::Ok);
        CHECK(resp.id == "request-1");
    }

    SECTION("handler echoes the request id in error responses") {
        const bool handling_throws = GENERATE(false, true);
        stub_svc.throw_on_get_active_module_configurations = handling_throws;
        const auto origin = handling_throws ? std::string("target_module") : std::string("ghost_module");
        const nlohmann::json request = {
            {"type", "Get"}, {"origin", origin}, {"request", {{"type", "Module"}}}, {"id", "request-2"}};

        invoke(request);

        REQUIRE(mock.published().size() == 1);
        const Response resp = parse_published_response(mock.published().front());
        CHECK(resp.status == ResponseStatus::Error);
        CHECK(resp.id == "request-2");
    }

    SECTION("handler ignores a request without id") {
        const nlohmann::json request = {
            {"type", "Get"}, {"origin", "target_module"}, {"request", {{"type", "Module"}}}};

        (*mock.registered_handlers().at(config_topic)->handler)(config_topic, request);

        CHECK(mock.published().empty());
    }

    SECTION("handler responds to Get::Module request") {
        const nlohmann::json request = {
            {"type", "Get"}, {"origin", "target_module"}, {"request", {{"type", "Module"}}}};

        invoke(request);

        REQUIRE(mock.published().size() == 1);
        const auto& [resp_topic, payload] = mock.published().front();
        CHECK(resp_topic == prefix + "modules/target_module/response");

        const Response resp = parse_published_response(mock.published().front());
        CHECK(resp.status == ResponseStatus::Ok);
        REQUIRE(resp.type.has_value());
        CHECK(resp.type.value() == Type::Get);
        const auto& get_resp = std::get<GetResponse>(resp.response);
        CHECK(get_resp.type == GetType::Module);
        CHECK(get_resp.data.contains("module_config"));
    }

    SECTION("handler responds to Get::All — includes own and accessible modules") {
        const nlohmann::json request = {{"type", "Get"}, {"origin", "manager_module"}, {"request", {{"type", "All"}}}};

        invoke(request);

        REQUIRE(mock.published().size() == 1);
        const Response resp = parse_published_response(mock.published().front());
        CHECK(resp.status == ResponseStatus::Ok);
        const auto& get_resp = std::get<GetResponse>(resp.response);
        CHECK(get_resp.type == GetType::All);
        // manager_module can always read its own config, and has allow_read for target_module
        CHECK(get_resp.data.contains("manager_module"));
        CHECK(get_resp.data.contains("target_module"));
        // restricted_module is not in manager_module's access list
        CHECK_FALSE(get_resp.data.contains("restricted_module"));
    }

    SECTION("handler responds to Get::All — restricted module only sees itself") {
        const nlohmann::json request = {
            {"type", "Get"}, {"origin", "restricted_module"}, {"request", {{"type", "All"}}}};

        invoke(request);

        const Response resp = parse_published_response(mock.published().back());
        CHECK(resp.status == ResponseStatus::Ok);
        const auto& get_resp = std::get<GetResponse>(resp.response);
        CHECK(get_resp.data.contains("restricted_module"));
        CHECK_FALSE(get_resp.data.contains("target_module"));
        CHECK_FALSE(get_resp.data.contains("manager_module"));
    }

    SECTION("handler responds to Get::AllMappings") {
        const nlohmann::json request = {
            {"type", "Get"}, {"origin", "manager_module"}, {"request", {{"type", "AllMappings"}}}};

        invoke(request);

        const Response resp = parse_published_response(mock.published().back());
        CHECK(resp.status == ResponseStatus::Ok);
        const auto& get_resp = std::get<GetResponse>(resp.response);
        CHECK(get_resp.type == GetType::AllMappings);
        // No explicit mappings defined in config, so accessible modules appear with empty mappings
        CHECK(get_resp.data.contains("manager_module"));
        CHECK(get_resp.data.contains("target_module"));
    }

    SECTION("handler responds to Get::Value") {
        const nlohmann::json request = {
            {"type", "Get"},
            {"origin", "manager_module"},
            {"request",
             {{"type", "Value"},
              {"identifier", {{"module_id", "target_module"}, {"configuration_parameter_name", "rw_param"}}}}}};

        invoke(request);

        const Response resp = parse_published_response(mock.published().back());
        CHECK(resp.status == ResponseStatus::Ok);
        const auto& get_resp = std::get<GetResponse>(resp.response);
        CHECK(get_resp.type == GetType::Value);
    }

    SECTION("handler returns AccessDenied when origin has no read access to target") {
        const nlohmann::json request = {
            {"type", "Get"},
            {"origin", "restricted_module"},
            {"request",
             {{"type", "Value"},
              {"identifier", {{"module_id", "target_module"}, {"configuration_parameter_name", "rw_param"}}}}}};

        invoke(request);

        const Response resp = parse_published_response(mock.published().back());
        CHECK(resp.status == ResponseStatus::AccessDenied);
    }

    SECTION("handler forwards Set request for ReadWrite param to target module") {
        // Pre-configure the mock so that get() (used to forward to target module) returns Accepted
        mock.set_get_response(make_ok_set_response("Accepted"));

        const nlohmann::json request = {
            {"type", "Set"},
            {"origin", "manager_module"},
            {"request",
             {{"identifier", {{"module_id", "target_module"}, {"configuration_parameter_name", "rw_param"}}},
              {"value", "new_value"}}}};

        invoke(request);

        // Verify the request was forwarded to the target module
        REQUIRE(mock.last_get_request().has_value());
        const auto& fwd = mock.last_get_request().value();
        CHECK(fwd.request_topic == prefix + "modules/target_module/config/set_request");
        CHECK(fwd.response_topic == prefix + "modules/target_module/config/set_response");
        REQUIRE(fwd.correlation_id.has_value());
        REQUIRE(fwd.request_data.has_value());
        const Request forwarded = nlohmann::json::parse(fwd.request_data.value());
        CHECK(forwarded.id == fwd.correlation_id.value());
        CHECK(forwarded.type == Type::Set);
        CHECK(std::get<SetRequest>(forwarded.request).value == "new_value");

        // Verify the response published back to the origin
        const Response resp = parse_published_response(mock.published().back());
        CHECK(resp.status == ResponseStatus::Ok);
        const auto& set_resp = std::get<SetResponse>(resp.response);
        CHECK(set_resp.status == SetResponseStatus::Accepted);
    }

    SECTION("handler does not persist ReadWrite value when module rejects") {
        mock.set_get_response(make_ok_set_response("Rejected"));

        const nlohmann::json request = {
            {"type", "Set"},
            {"origin", "manager_module"},
            {"request",
             {{"identifier", {{"module_id", "target_module"}, {"configuration_parameter_name", "rw_param"}}},
              {"value", "bad_value"}}}};

        invoke(request);

        const Response resp = parse_published_response(mock.published().back());
        CHECK(resp.status == ResponseStatus::Ok);
        const auto& set_resp = std::get<SetResponse>(resp.response);
        CHECK(set_resp.status == SetResponseStatus::Rejected);
    }

    SECTION("handler returns AccessDenied when origin has no write access to target") {
        const nlohmann::json request = {
            {"type", "Set"},
            {"origin", "restricted_module"},
            {"request",
             {{"identifier", {{"module_id", "target_module"}, {"configuration_parameter_name", "rw_param"}}},
              {"value", "new_value"}}}};

        invoke(request);

        // No forwarding should have happened
        CHECK_FALSE(mock.last_get_request().has_value());

        const Response resp = parse_published_response(mock.published().back());
        CHECK(resp.status == ResponseStatus::AccessDenied);
    }

    SECTION("handler persists ReadOnly param without forwarding when allow_set_read_only is granted") {
        const nlohmann::json request = {
            {"type", "Set"},
            {"origin", "manager_module"},
            {"request",
             {{"identifier", {{"module_id", "target_module"}, {"configuration_parameter_name", "ro_param"}}},
              {"value", "new_fixed"}}}};

        invoke(request);

        // ReadOnly set is handled locally; no forwarding via get() to target module
        CHECK_FALSE(mock.last_get_request().has_value());

        // Response status is Ok regardless of storage result
        const Response resp = parse_published_response(mock.published().back());
        CHECK(resp.status == ResponseStatus::Ok);
    }

    SECTION("handler returns Error for unknown origin module") {
        const nlohmann::json request = {
            {"type", "Set"},
            {"origin", "no_such_module"},
            {"request",
             {{"identifier", {{"module_id", "target_module"}, {"configuration_parameter_name", "rw_param"}}},
              {"value", "x"}}}};

        invoke(request);

        const Response resp = parse_published_response(mock.published().back());
        CHECK(resp.status == ResponseStatus::Error);
    }

    SECTION("handler returns Error for unknown config parameter") {
        const nlohmann::json request = {
            {"type", "Set"},
            {"origin", "manager_module"},
            {"request",
             {{"identifier", {{"module_id", "target_module"}, {"configuration_parameter_name", "no_such_param"}}},
              {"value", "x"}}}};

        invoke(request);

        const Response resp = parse_published_response(mock.published().back());
        CHECK(resp.status == ResponseStatus::Error);
    }
}

// ─── Integration: real handler wired to the real core ────────────────────────
//
// The suites above test MqttConfigServiceHandler against StubConfigService and (elsewhere)
// ConfigServiceCore against hand-written lambdas. This TEST_CASE wires the two real halves
// together - only the MQTT transport is mocked - so the wire-visible behavior is asserted
// against the core's real semantics instead of a stub's beliefs about them.
TEST_CASE("MqttConfigServiceHandler wired to a real ConfigServiceCore", "[config_service][integration]") {
    const std::string prefix = "everest/";
    MockMQTTAbstraction mock(prefix);

    const auto bin_dir = get_bin_dir().string() + "/";
    ManagerSettings ms(bin_dir + "config_service_test/", bin_dir + "config_service_test/config.yaml");
    ms.validate_schema = false;

    auto db = std::make_shared<everest::db::sqlite::Connection>("file::memory:?cache=shared");
    REQUIRE(db->open_connection());
    everest::db::sqlite::SchemaUpdater updater{db.get()};
    REQUIRE(updater.apply_migration_files(bin_dir + "migrations", TARGET_MIGRATION_FILE_VERSION));

    ConfigServiceCore core(ms, db);

    // Same modules and access rules as the config_service_test fixture, loaded through the real
    // yaml/manifest validation path into the real storage.
    const std::string config_yaml = R"(
active_modules:
  target_module:
    module: TESTCSTarget
    config_module:
      rw_param: "initial"
      ro_param: "fixed"
  manager_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello"
    config_implementation:
      main:
        valid_config_entry: "hello"
    access:
      config:
        modules:
          target_module:
            allow_read: true
            allow_write: true
            allow_set_read_only: true
  restricted_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello"
    config_implementation:
      main:
        valid_config_entry: "hello"
)";
    auto load_result = core.load_from_yaml(config_yaml, "integration", 0);
    INFO(load_result.error_message);
    REQUIRE(load_result.success);
    // Slot 0 did not exist but is the default active slot: the load must already be effective.
    CHECK(core.get_active_module_configurations()->count("target_module") == 1);
    core.mark_active_slot(0);
    core.reinitialize_from_db(true);

    MqttConfigServiceHandler service(mock, core);

    const std::string config_topic = prefix + "config/request";
    auto invoke = [&](nlohmann::json req) {
        REQUIRE(mock.registered_handlers().count(config_topic) == 1);
        if (not req.contains("id")) {
            req["id"] = "request-id";
        }
        (*mock.registered_handlers().at(config_topic)->handler)(config_topic, req);
    };

    // Registers the runtime set-parameter forwarder the way the manager wires it: forward to
    // target module via the handler and map the module's reply.
    const auto register_manager_style_forwarder = [&core, &service]() {
        core.register_set_runtime_parameter_handler(
            [&service](const everest::config::ConfigurationParameterIdentifier& cfg_param_id,
                       const std::string& value) {
                const auto result = service.cmd_set_cfg_param(cfg_param_id, value);
                if (not result.has_value()) {
                    return SetParameterResponse::SetCallFailed;
                }
                switch (result->status) {
                case SetResponseStatus::Accepted:
                    return SetParameterResponse::ModuleReplied_Applied;
                case SetResponseStatus::RebootRequired:
                    return SetParameterResponse::ModuleReplied_RequiresRestart;
                default:
                    return SetParameterResponse::ModuleReplied_Rejected;
                }
            });
    };

    const nlohmann::json set_rw_param_request = {
        {"type", "Set"},
        {"origin", "manager_module"},
        {"request",
         {{"identifier", {{"module_id", "target_module"}, {"configuration_parameter_name", "rw_param"}}},
          {"value", "new_value"}}}};

    // The requesting module's response, without the change notifications sent to other modules
    const auto published_responses = [&mock, &prefix]() {
        std::vector<std::pair<std::string, nlohmann::json>> responses;
        for (const auto& entry : mock.published()) {
            if (entry.first == prefix + "modules/manager_module/response") {
                responses.push_back(entry);
            }
        }
        return responses;
    };

    SECTION("Set of a ReadWrite param is forwarded to the running module; its Accepted reply applies at runtime") {
        register_manager_style_forwarder();
        core.set_modules_running();
        mock.set_get_response(nlohmann::json{{"status", "Ok"},
                                             {"status_info", ""},
                                             {"type", "Set"},
                                             {"response", {{"status", "Accepted"}, {"status_info", ""}}}});

        invoke(set_rw_param_request);

        // The forward really went out to the target module's set_request topic.
        REQUIRE(mock.last_get_request().has_value());
        CHECK(mock.last_get_request()->request_topic == prefix + "modules/target_module/config/set_request");
        CHECK(mock.last_get_request()->response_topic == prefix + "modules/target_module/config/set_response");

        const auto responses = published_responses();
        REQUIRE(responses.size() == 1);
        const Response resp = parse_published_response(responses.front());
        CHECK(resp.status == ResponseStatus::Ok);
        REQUIRE(resp.type.has_value());
        CHECK(resp.type.value() == Type::Set);
        const auto& set_resp = std::get<SetResponse>(resp.response);
        CHECK(set_resp.status == SetResponseStatus::Accepted);

        // Persisted (persist-first) ...
        everest::config::SqliteStorage storage(db, 0);
        auto persisted = storage.get_configuration_parameter({"target_module", "rw_param", "!module"});
        REQUIRE(persisted.status == everest::config::GetSetResponseStatus::OK);
        CHECK(std::get<std::string>(persisted.configuration_parameter.value().value) == "new_value");

        // ... and, because the module confirmed the runtime change, applied in memory too.
        auto active_configs = core.get_active_module_configurations();
        const auto& params = active_configs->at("target_module").configuration_parameters.at("!module");
        const auto param_it =
            std::find_if(params.begin(), params.end(), [](const auto& p) { return p.name == "rw_param"; });
        REQUIRE(param_it != params.end());
        CHECK(std::get<std::string>(param_it->value) == "new_value");
    }

    SECTION("Set of a ReadWrite param persists and reports RebootRequired when the module does not respond") {
        register_manager_style_forwarder();
        core.set_modules_running();
        // The forward reaches MQTT but the module replies with an error (e.g. timeout): the change
        // is persisted (WillApplyOnRestart), and reported as RebootRequired.
        mock.set_get_response(nlohmann::json{{"status", "Error"}, {"status_info", "timeout"}});

        invoke(set_rw_param_request);

        const auto responses = published_responses();
        REQUIRE(responses.size() == 1);
        const Response resp = parse_published_response(responses.front());
        CHECK(resp.status == ResponseStatus::Ok);
        REQUIRE(resp.type.has_value());
        CHECK(resp.type.value() == Type::Set);
        const auto& set_resp = std::get<SetResponse>(resp.response);
        CHECK(set_resp.status == SetResponseStatus::RebootRequired);

        // The change is really persisted in the core's storage ...
        everest::config::SqliteStorage storage(db, 0);
        auto persisted = storage.get_configuration_parameter({"target_module", "rw_param", "!module"});
        REQUIRE(persisted.status == everest::config::GetSetResponseStatus::OK);
        CHECK(std::get<std::string>(persisted.configuration_parameter.value().value) == "new_value");

        // ... while the in-memory (runtime) value stays untouched until the next restart.
        auto active_configs = core.get_active_module_configurations();
        const auto& params = active_configs->at("target_module").configuration_parameters.at("!module");
        const auto param_it =
            std::find_if(params.begin(), params.end(), [](const auto& p) { return p.name == "rw_param"; });
        REQUIRE(param_it != params.end());
        CHECK(std::get<std::string>(param_it->value) == "initial");
    }

    SECTION("registering nullptr clears the forwarder slot") {
        // It's possible to unregister a runtime_parameter_handler by setting it to nullptr.
        register_manager_style_forwarder();
        core.set_modules_running();

        core.register_set_runtime_parameter_handler(nullptr);

        invoke(set_rw_param_request);

        const auto responses = published_responses();
        REQUIRE(responses.size() == 1);
        const Response resp = parse_published_response(responses.front());
        CHECK(resp.status == ResponseStatus::Ok);
        const auto& set_resp = std::get<SetResponse>(resp.response);
        CHECK(set_resp.status == SetResponseStatus::RebootRequired);
        CHECK(set_resp.status_info.find("No runtime-change callback") != std::string::npos);
    }

    SECTION("Get::Module returns the real core's configuration") {
        const nlohmann::json request = {
            {"type", "Get"}, {"origin", "target_module"}, {"request", {{"type", "Module"}}}};

        invoke(request);

        REQUIRE(mock.published().size() == 1);
        const Response resp = parse_published_response(mock.published().front());
        CHECK(resp.status == ResponseStatus::Ok);
        const auto& get_resp = std::get<GetResponse>(resp.response);
        CHECK(get_resp.type == GetType::Module);
        REQUIRE(get_resp.data.contains("module_config"));
        const auto dump = get_resp.data.dump();
        CHECK(dump.find("rw_param") != std::string::npos);
        CHECK(dump.find("initial") != std::string::npos);
    }

    SECTION("Access rules from the real configuration are enforced") {
        const nlohmann::json request = {
            {"type", "Set"},
            {"origin", "restricted_module"},
            {"request",
             {{"identifier", {{"module_id", "target_module"}, {"configuration_parameter_name", "rw_param"}}},
              {"value", "new_value"}}}};

        invoke(request);

        REQUIRE(mock.published().size() == 1);
        const Response resp = parse_published_response(mock.published().front());
        CHECK(resp.status == ResponseStatus::AccessDenied);

        // Nothing was persisted
        everest::config::SqliteStorage storage(db, 0);
        auto persisted = storage.get_configuration_parameter({"target_module", "rw_param", "!module"});
        REQUIRE(persisted.status == everest::config::GetSetResponseStatus::OK);
        CHECK(std::get<std::string>(persisted.configuration_parameter.value().value) == "initial");
    }

    SECTION("Set of an unknown parameter surfaces the real core's DoesNotExist as an error") {
        const nlohmann::json request = {
            {"type", "Set"},
            {"origin", "manager_module"},
            {"request",
             {{"identifier", {{"module_id", "target_module"}, {"configuration_parameter_name", "no_such_param"}}},
              {"value", "new_value"}}}};

        invoke(request);

        REQUIRE(mock.published().size() == 1);
        const Response resp = parse_published_response(mock.published().front());
        CHECK(resp.status == ResponseStatus::Error);
        CHECK(resp.status_info.find("not found") != std::string::npos);
    }

    const auto updates_topic = [&prefix](const std::string& module_id) {
        return prefix + "modules/" + module_id + "/config/updates";
    };
    const auto external = Origin{true, std::nullopt};
    const ConfigParameterUpdate rw_param_update{{"target_module", "rw_param", std::nullopt}, "external_value"};
    const auto published_topics = [&mock]() {
        std::set<std::string> topics;
        for (const auto& [topic, payload] : mock.published()) {
            topics.insert(topic);
        }
        return topics;
    };

    SECTION("An accepted change is sent only to modules allowed to read the changed module") {
        register_manager_style_forwarder();
        core.set_modules_running();
        mock.set_get_response(nlohmann::json{{"status", "Ok"},
                                             {"status_info", ""},
                                             {"type", "Set"},
                                             {"response", {{"status", "Accepted"}, {"status_info", ""}}}});

        const auto result =
            core.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {rw_param_update}, external);
        REQUIRE(result.status == SetConfigParameterStatus::Ok);

        CHECK(published_topics() ==
              std::set<std::string>{updates_topic("manager_module"), updates_topic("target_module")});
        const auto& [topic, payload] = mock.published().front();
        CHECK(payload.at("msg_type") == "ConfigurationRequest");
        const ConfigUpdateNotification notification = payload.at("data");
        CHECK(notification.identifier.module_id == "target_module");
        CHECK(notification.identifier.configuration_parameter_name == "rw_param");
        CHECK(notification.value == "external_value");
        CHECK(notification.status == SetResponseStatus::Accepted);
        CHECK_FALSE(notification.origin.has_value());
    }

    SECTION("A change applied only on the next start is sent as RebootRequired") {
        core.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {rw_param_update}, external);

        REQUIRE_FALSE(mock.published().empty());
        for (const auto& [topic, payload] : mock.published()) {
            const ConfigUpdateNotification notification = payload.at("data");
            CHECK(notification.status == SetResponseStatus::RebootRequired);
        }
    }

    SECTION("The module that requested a change is not notified about it") {
        register_manager_style_forwarder();
        core.set_modules_running();
        mock.set_get_response(nlohmann::json{{"status", "Ok"},
                                             {"status_info", ""},
                                             {"type", "Set"},
                                             {"response", {{"status", "Accepted"}, {"status_info", ""}}}});

        invoke(set_rw_param_request);

        for (const auto& [topic, payload] : mock.published()) {
            CHECK(topic != updates_topic("manager_module"));
        }
    }

    SECTION("The changed module is notified about a change that another module requested") {
        core.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {rw_param_update},
                                   Origin{false, std::string("restricted_module")});

        CHECK(published_topics().count(updates_topic("target_module")) == 1);
        CHECK(published_topics().count(updates_topic("restricted_module")) == 0);
    }

    SECTION("A change requested by another module carries its origin") {
        const auto result = core.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {rw_param_update},
                                                       Origin{false, std::string("restricted_module")});
        REQUIRE(result.status == SetConfigParameterStatus::Ok);

        REQUIRE_FALSE(mock.published().empty());
        for (const auto& [topic, payload] : mock.published()) {
            const ConfigUpdateNotification notification = payload.at("data");
            REQUIRE(notification.origin.has_value());
            CHECK(notification.origin.value() == "restricted_module");
        }
    }

    SECTION("A change that is not accepted is not sent") {
        const ConfigParameterUpdate unknown{{"target_module", "no_such_param", std::nullopt}, "x"};

        core.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {unknown}, external);

        CHECK(mock.published().empty());
    }

    SECTION("A change of a slot that is not active is not sent") {
        const auto duplicate = core.duplicate_slot(0, std::string("inactive"));
        REQUIRE(duplicate.success);
        REQUIRE(duplicate.slot_id.has_value());

        const auto result = core.set_config_parameters(duplicate.slot_id.value(), {rw_param_update}, external);
        REQUIRE(result.status == SetConfigParameterStatus::Ok);

        CHECK(mock.published().empty());
    }

    SECTION("Nothing is sent once the handler is destroyed") {
        { MqttConfigServiceHandler second_service(mock, core); }
        mock.clear_published();

        core.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {rw_param_update}, external);

        // only the still existing first handler publishes, once per receiving module
        CHECK(mock.published().size() == published_topics().size());
    }
}

TEST_CASE("ConfigServiceClient::register_config_update_handler", "[config_service]") {
    const std::string prefix = "everest/";
    const std::string module_id = "my_module";
    const std::string topic = prefix + "modules/" + module_id + "/config/updates";

    const std::map<std::string, std::string, std::less<>> module_names = {
        {module_id, "MyModule"}, {"module_a", "TypeA"}, {"module_b", "TypeB"}, {"module_c", "TypeC"}};
    everest::config::ConfigAccess config_access;
    config_access.modules["module_a"].allow_read = true;
    config_access.modules["module_b"].allow_read = true;
    config_access.modules["module_c"].allow_read = true;

    auto mock = std::make_shared<MockMQTTAbstraction>(prefix);
    ConfigServiceClient client(mock, module_id, module_names, everest::config::Access{config_access});

    std::vector<ConfigUpdateNotification> received_a;
    std::vector<ConfigUpdateNotification> received_b;
    client.register_config_update_handler("module_a", [&received_a](const ConfigUpdateNotification& notification) {
        received_a.push_back(notification);
    });
    client.register_config_update_handler("module_b", [&received_b](const ConfigUpdateNotification& notification) {
        received_b.push_back(notification);
    });

    const auto deliver = [&](const nlohmann::json& data) {
        REQUIRE(mock->registered_handlers().count(topic) == 1);
        (*mock->registered_handlers().at(topic)->handler)(topic, data);
    };

    SECTION("subscribes once to the module's own update topic") {
        CHECK(mock->registered_handlers().size() == 1);
        CHECK(mock->registered_handlers().at(topic)->type == HandlerType::ConfigurationRequest);
    }

    SECTION("dispatches a notification to the handlers of the changed module") {
        deliver(ConfigUpdateNotification{{"module_a", "param", std::string("main")},
                                         "42",
                                         SetResponseStatus::RebootRequired,
                                         std::string("other_module")});

        REQUIRE(received_a.size() == 1);
        CHECK(received_b.empty());
        CHECK(received_a.front().identifier.configuration_parameter_name == "param");
        CHECK(received_a.front().identifier.module_implementation_id == std::optional<std::string>("main"));
        CHECK(received_a.front().value == "42");
        CHECK(received_a.front().status == SetResponseStatus::RebootRequired);
        CHECK(received_a.front().origin == std::optional<std::string>("other_module"));
    }

    SECTION("ignores notifications of modules without a handler") {
        deliver(ConfigUpdateNotification{{"module_c", "param", std::nullopt}, "1", SetResponseStatus::Accepted, {}});

        CHECK(received_a.empty());
        CHECK(received_b.empty());
    }

    SECTION("ignores malformed notifications") {
        deliver(nlohmann::json{{"value", "1"}});

        CHECK(received_a.empty());
        CHECK(received_b.empty());
    }

    SECTION("calls every handler registered for a module") {
        int second_calls = 0;
        client.register_config_update_handler("module_a",
                                              [&second_calls](const ConfigUpdateNotification&) { ++second_calls; });

        deliver(ConfigUpdateNotification{{"module_a", "param", std::nullopt}, "1", SetResponseStatus::Accepted, {}});

        CHECK(received_a.size() == 1);
        CHECK(second_calls == 1);
    }

    SECTION("does not call a handler once it is unregistered") {
        int calls = 0;
        const auto unregister =
            client.register_config_update_handler("module_a", [&calls](const ConfigUpdateNotification&) { ++calls; });

        REQUIRE(unregister.has_value());
        unregister.value()();
        deliver(ConfigUpdateNotification{{"module_a", "param", std::nullopt}, "1", SetResponseStatus::Accepted, {}});

        CHECK(calls == 0);
        CHECK(received_a.size() == 1);
    }

    SECTION("a handler may unregister a handler that follows it") {
        int calls = 0;
        std::optional<std::function<void()>> unregister_second;
        client.register_config_update_handler(
            "module_c", [&unregister_second](const ConfigUpdateNotification&) { unregister_second.value()(); });
        unregister_second =
            client.register_config_update_handler("module_c", [&calls](const ConfigUpdateNotification&) { ++calls; });
        REQUIRE(unregister_second.has_value());

        deliver(ConfigUpdateNotification{{"module_c", "param", std::nullopt}, "1", SetResponseStatus::Accepted, {}});

        CHECK(calls == 0);
    }
}

TEST_CASE("ConfigServiceClient::register_config_update_handler checks the module and its access", "[config_service]") {
    const std::string prefix = "everest/";
    const std::string module_id = "my_module";
    const std::map<std::string, std::string, std::less<>> module_names = {
        {module_id, "MyModule"}, {"readable", "TypeA"}, {"unreadable", "TypeB"}};
    const auto no_op = [](const ConfigUpdateNotification&) {};

    auto mock = std::make_shared<MockMQTTAbstraction>(prefix);

    SECTION("rejects an unknown module") {
        everest::config::ConfigAccess config_access;
        config_access.allow_global_read = true;
        ConfigServiceClient client(mock, module_id, module_names, everest::config::Access{config_access});

        CHECK_FALSE(client.register_config_update_handler("unknown", no_op).has_value());
        CHECK(mock->registered_handlers().empty());
    }

    SECTION("rejects a module that may not be read") {
        everest::config::ConfigAccess config_access;
        config_access.modules["readable"].allow_read = true;
        ConfigServiceClient client(mock, module_id, module_names, everest::config::Access{config_access});

        CHECK_FALSE(client.register_config_update_handler("unreadable", no_op).has_value());
        CHECK(mock->registered_handlers().empty());
        CHECK(client.register_config_update_handler("readable", no_op).has_value());
    }

    SECTION("accepts every module with allow_global_read") {
        everest::config::ConfigAccess config_access;
        config_access.allow_global_read = true;
        ConfigServiceClient client(mock, module_id, module_names, everest::config::Access{config_access});

        CHECK(client.register_config_update_handler("readable", no_op).has_value());
        CHECK(client.register_config_update_handler("unreadable", no_op).has_value());
    }

    SECTION("accepts the module itself without any access rules") {
        ConfigServiceClient client(mock, module_id, module_names, everest::config::Access{});

        CHECK(client.register_config_update_handler(module_id, no_op).has_value());
        CHECK_FALSE(client.register_config_update_handler("readable", no_op).has_value());
    }
}
