// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "evse_security_consumer_API.hpp"

#include <everest_api_types/evse_security/API.hpp>
#include <everest_api_types/evse_security/codec.hpp>
#include <everest_api_types/evse_security/json_codec.hpp>
#include <everest_api_types/evse_security/wrapper.hpp>
#include <everest_api_types/generic/codec.hpp>
#include <everest_api_types/utilities/codec.hpp>
#include <everest_api_types/utilities/request_reply.hpp>

#include <utility>

namespace module {

namespace API_types_ext = API_types::evse_security;
using ev_API::deserialize_request;

void evse_security_consumer_API::init() {
    invoke_init(*p_main);

    API_types_entry::CommunicationParameters comm_params{};
    comm_params.heartbeat_period_ms = config.cfg_heartbeat_interval_ms;
    comm_params.communication_check_period_s = config.cfg_communication_check_to_s;
    helper.init(comm_params);
}

void evse_security_consumer_API::ready() {
    invoke_ready(*p_main);

    // setup commands now, as the target modules are ready
    generate_api_cmd_is_ca_certificate_installed();
    generate_api_cmd_get_leaf_certificate_info();
    generate_api_cmd_get_verify_location();

    helper.generate_api_var_communication_check(&comm_check);
    comm_check.start(config.cfg_communication_check_to_s);
    helper.setup_heartbeat_generator(&comm_check, config.cfg_heartbeat_interval_ms);
    helper.publish_ready_beacon();
}

void evse_security_consumer_API::shutdown() {
    // nothing that is still queued may be executed once the framework is shutting down
    helper.stop_requests();
    invoke_shutdown(*p_main);
}

void evse_security_consumer_API::generate_api_cmd_is_ca_certificate_installed() {
    helper.subscribe_api_request<API_types_ext::CaCertificateType>(
        "is_ca_certificate_installed", [this](API_types_ext::CaCertificateType const& payload) {
            return r_evse_security->call_is_ca_certificate_installed(to_internal_api(payload));
        });
}

void evse_security_consumer_API::generate_api_cmd_get_leaf_certificate_info() {
    helper.subscribe_api_request<API_types_ext::GetLeafCertificateInfoRequest>(
        "get_leaf_certificate_info", [this](API_types_ext::GetLeafCertificateInfoRequest const& payload) {
            auto int_res = r_evse_security->call_get_leaf_certificate_info(
                to_internal_api(payload.certificate_type), to_internal_api(payload.encoding), payload.include_ocsp);
            auto ext_res = API_types_ext::to_external_api(int_res);
            return serialize(ext_res);
        });
}

void evse_security_consumer_API::generate_api_cmd_get_verify_location() {
    helper.subscribe_api_request<API_types_ext::CaCertificateType>(
        "get_verify_location", [this](API_types_ext::CaCertificateType const& payload) {
            return r_evse_security->call_get_verify_location(to_internal_api(payload));
        });
}

} // namespace module
