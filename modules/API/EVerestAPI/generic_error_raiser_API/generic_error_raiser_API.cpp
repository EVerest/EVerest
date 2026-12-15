// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "generic_error_raiser_API.hpp"

#include <everest_api_types/generic/codec.hpp>
#include <everest_api_types/generic/string.hpp>
#include <everest_api_types/utilities/ErrorConversions.hpp>
#include <everest_api_types/utilities/codec.hpp>

#include <utils/error.hpp>

namespace module {

using ev_API::deserialize;
namespace API_generic = API_types::generic;

void generic_error_raiser_API::init() {
    invoke_init(*p_main);

    API_types_entry::CommunicationParameters comm_params{};
    comm_params.heartbeat_period_ms = config.cfg_heartbeat_interval_ms;
    comm_params.communication_check_period_s = config.cfg_communication_check_to_s;
    helper.init(comm_params);
}

void generic_error_raiser_API::ready() {
    invoke_ready(*p_main);

    generate_api_var_raise_error();
    generate_api_var_clear_error();
    generate_api_var_update_error();

    helper.generate_api_var_communication_check(&comm_check);
    comm_check.start(config.cfg_communication_check_to_s);
    helper.setup_heartbeat_generator(&comm_check, config.cfg_heartbeat_interval_ms);
    helper.publish_ready_beacon();
}

void generic_error_raiser_API::generate_api_var_raise_error() {
    helper.subscribe_api_topic("raise_error", [=](const std::string& data) {
        API_generic::Error error;
        if (deserialize(data, error)) {
            auto sub_type_str = error.sub_type ? error.sub_type.value() : "";
            auto message_str = error.message ? error.message.value() : "";
            auto error_str = make_error_string(error);
            auto ev_error = p_main->error_factory->create_error(error_str, sub_type_str, message_str,
                                                                Everest::error::Severity::High,
                                                                ev_API::to_trigger_value(error.trigger_value));

            p_main->raise_error(ev_error);
            return true;
        }
        return false;
    });
}

std::string generic_error_raiser_API::make_error_string(API_generic::Error const& error) {
    auto error_str = API_generic::trimmed(serialize(error.type));
    auto result = "generic/" + error_str;
    return result;
}

void generic_error_raiser_API::generate_api_var_clear_error() {
    helper.subscribe_api_topic("clear_error", [=](const std::string& data) {
        API_generic::Error error;
        if (deserialize(data, error)) {
            std::string error_str = make_error_string(error);
            p_main->clear_error(error_str, error.sub_type.value_or(""), ev_API::to_trigger_value(error.trigger_value));
            return true;
        }
        return false;
    });
}

void generic_error_raiser_API::generate_api_var_update_error() {
    helper.subscribe_api_topic("update_error", [=](const std::string& data) {
        API_generic::Error error;
        if (deserialize(data, error)) {
            auto sub_type_str = error.sub_type ? error.sub_type.value() : "";
            auto message_str = error.message ? error.message.value() : "";
            auto error_str = make_error_string(error);
            auto ev_error = p_main->error_factory->create_error(error_str, sub_type_str, message_str,
                                                                Everest::error::Severity::High,
                                                                ev_API::to_trigger_value(error.trigger_value));
            if (!p_main->update_error(ev_error)) {
                EVLOG_debug << "update_error ignored, error is not active: " << error_str;
            }
            return true;
        }
        return false;
    });
}

} // namespace module
