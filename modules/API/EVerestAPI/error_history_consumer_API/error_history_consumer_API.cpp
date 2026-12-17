// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "error_history_consumer_API.hpp"

#include "error_wrapper.hpp"
#include <everest_api_types/error_history/API.hpp>
#include <everest_api_types/error_history/codec.hpp>
#include <everest_api_types/error_history/json_codec.hpp>
#include <everest_api_types/error_history/wrapper.hpp>
#include <everest_api_types/generic/codec.hpp>
#include <everest_api_types/utilities/codec.hpp>
#include <everest_api_types/utilities/request_reply.hpp>

#include <map>
#include <utility>
#include <vector>

#include <generated/types/error_history.hpp>

namespace module {

using ev_API::deserialize_request;

void error_history_consumer_API::init() {
    invoke_init(*p_main);

    API_types_entry::CommunicationParameters comm_params{};
    comm_params.heartbeat_period_ms = config.cfg_heartbeat_interval_ms;
    comm_params.communication_check_period_s = config.cfg_communication_check_to_s;
    helper.init(comm_params);

    // setup var forwarding before modules start publishing
    generate_api_var_error_events();
}

void error_history_consumer_API::ready() {
    invoke_ready(*p_main);

    // setup commands now, as the target modules are ready
    generate_api_cmd_active_errors();
    generate_api_cmd_get_errors();

    helper.generate_api_var_communication_check(&comm_check);

    comm_check.start(config.cfg_communication_check_to_s);
    helper.setup_heartbeat_generator(&comm_check, config.cfg_heartbeat_interval_ms);

    helper.publish_ready_beacon();
}

auto error_history_consumer_API::forward_and_cache_api_var(std::string const& var) {
    return helper.forward_and_cache_api_var(var, config.latch_variable_values, [](auto const& val) {
        using namespace API_types_ext;
        return serialize(to_external_api(val));
    });
}

void error_history_consumer_API::generate_api_cmd_active_errors() {
    using namespace API_types_ext;
    helper.subscribe_api_topic("active_errors", [=](std::string const& data) {
        std::optional<std::string> reply_to;
        if (deserialize_request(data, reply_to)) {
            types::error_history::FilterArguments&& filter{};
            filter.state_filter = types::error_history::State::Active;
            auto active_errors = r_error_history->call_get_errors(std::move(filter));
            auto reply = to_external_api(active_errors);
            mqtt_v.publish_reply(reply_to, serialize(reply));
            return true;
        }
        return false;
    });
}

void error_history_consumer_API::generate_api_cmd_get_errors() {
    using namespace API_types_ext;
    helper.subscribe_api_topic("get_errors", [=](std::string const& data) {
        std::optional<std::string> reply_to;
        API_types_ext::FilterArguments_External payload;
        if (deserialize_request(data, reply_to, payload)) {
            auto errors = r_error_history->call_get_errors(to_internal_api(payload));
            auto reply = to_external_api(errors);
            mqtt_v.publish_reply(reply_to, serialize(reply));
            return true;
        }
        return false;
    });
}

void error_history_consumer_API::generate_api_var_error_events() {
    auto convert = [](auto const& ftor) {
        return [ftor](auto&& elem) { return ftor(error_converter::framework_to_internal_api(elem)); };
    };
    subscribe_global_all_errors(convert(forward_and_cache_api_var("error_raised")),
                                convert(forward_and_cache_api_var("error_cleared")),
                                convert(forward_and_cache_api_var("error_updated")));
}

} // namespace module
