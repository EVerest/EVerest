// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#ifndef OCPP_CONSUMER_API_HPP
#define OCPP_CONSUMER_API_HPP

//
// AUTO GENERATED - MARKED REGIONS WILL BE KEPT
// template version 7
//

#include "ld-ev.hpp"

// headers for provided interface implementations
#include <generated/interfaces/generic_error/Implementation.hpp>
#include <generated/interfaces/ocpp_data_transfer/Implementation.hpp>
#include <generated/interfaces/ocpp_remote_start_validator/Implementation.hpp>

// headers for required interface implementations
#include <generated/interfaces/ocpp/Interface.hpp>
#include <generated/interfaces/ocpp_data_transfer/Interface.hpp>

// ev@4bf81b14-a215-475c-a1d3-0a484ae48918:v1
// insert your custom include headers here
#include <everest_api_module_helpers/ApiHelper.hpp>
#include <everest_api_types/entrypoint/API.hpp>

namespace ev_API = everest::lib::API;
namespace API_types = ev_API::V1_0::types;
namespace API_types_entry = API_types::entrypoint;
// ev@4bf81b14-a215-475c-a1d3-0a484ae48918:v1

namespace module {

struct Conf {
    int cfg_communication_check_to_s;
    int cfg_heartbeat_interval_ms;
    int cfg_request_reply_to_s;
    bool latch_variable_values;
};

class ocpp_consumer_API : public Everest::ModuleBase {
public:
    ocpp_consumer_API() = delete;
    ocpp_consumer_API(const ModuleInfo& info, Everest::MqttProvider& mqtt_provider,
                      std::unique_ptr<ocpp_data_transferImplBase> p_main,
                      std::unique_ptr<ocpp_remote_start_validatorImplBase> p_remote_start_validator,
                      std::unique_ptr<generic_errorImplBase> p_generic_error, std::unique_ptr<ocppIntf> r_ocpp,
                      std::unique_ptr<ocpp_data_transferIntf> r_data_transfer, Conf& config) :
        ModuleBase(info),
        mqtt(mqtt_provider),
        p_main(std::move(p_main)),
        p_remote_start_validator(std::move(p_remote_start_validator)),
        p_generic_error(std::move(p_generic_error)),
        r_ocpp(std::move(r_ocpp)),
        r_data_transfer(std::move(r_data_transfer)),
        config(config){};

    Everest::MqttProvider& mqtt;
    const std::unique_ptr<ocpp_data_transferImplBase> p_main;
    const std::unique_ptr<ocpp_remote_start_validatorImplBase> p_remote_start_validator;
    const std::unique_ptr<generic_errorImplBase> p_generic_error;
    const std::unique_ptr<ocppIntf> r_ocpp;
    const std::unique_ptr<ocpp_data_transferIntf> r_data_transfer;
    const Conf& config;

    // ev@1fce4c5e-0ab8-41bb-90f7-14277703d2ac:v1
    // insert your public definitions here
    ev_API::Mqtt::ValidatingMqttProxy mqtt_v{mqtt};
    ev_API::ApiHelper helper{info, mqtt_v, {{"ocpp_consumer", 1}}, get_config_service_client()};
    bool communication_check_failed();
    // ev@1fce4c5e-0ab8-41bb-90f7-14277703d2ac:v1

protected:
    // ev@4714b2ab-a24f-4b95-ab81-36439e1478de:v1
    // insert your protected definitions here
    // ev@4714b2ab-a24f-4b95-ab81-36439e1478de:v1

private:
    friend class LdEverest;
    void init();
    void ready();
    void shutdown();

    // ev@211cfdbe-f69a-4cd6-a4ec-f8aaa3d1b6c8:v1
    // insert your private definitions here
    auto forward_and_cache_api_var(std::string const& var);

    void generate_api_cmd_data_transfer();
    void generate_api_cmd_get_variables();
    void generate_api_cmd_set_variables();
    void generate_api_cmd_monitor_variables();
    void generate_api_cmd_monitor_and_get_variables();
    void generate_api_cmd_change_availability();
    void generate_api_cmd_security_event();

    void generate_api_var_security_event();
    void generate_api_var_connection_status();
    void generate_api_var_implementation_ready();
    void generate_api_var_boot_notification_response();
    void generate_api_var_ocpp_transaction_event();
    void generate_api_var_event_data();
    void generate_api_var_charging_schedules();
    void generate_api_var_ocpp_message();

    ev_API::CommCheckHandler<generic_errorImplBase> comm_check{"generic/CommunicationFault",
                                                               ev_API::bridge_connection_lost_message, p_generic_error};
    // ev@211cfdbe-f69a-4cd6-a4ec-f8aaa3d1b6c8:v1
};

// ev@087e516b-124c-48df-94fb-109508c7cda9:v1
// insert other definitions here
// ev@087e516b-124c-48df-94fb-109508c7cda9:v1

} // namespace module

#endif // OCPP_CONSUMER_API_HPP
