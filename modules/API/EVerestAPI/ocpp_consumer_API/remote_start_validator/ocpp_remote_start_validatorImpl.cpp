// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "ocpp_remote_start_validatorImpl.hpp"

#include <chrono>
#include <variant>

#include <everest_api_types/ocpp/codec.hpp>
#include <everest_api_types/ocpp/json_codec.hpp>
#include <everest_api_types/ocpp/wrapper.hpp>
#include <everest_api_types/utilities/AsyncApiRequestReply.hpp>

using namespace everest::lib::API;
namespace API_types_ext = everest::lib::API::V1_0::types::ocpp;

namespace module {
namespace remote_start_validator {

void ocpp_remote_start_validatorImpl::init() {
}

void ocpp_remote_start_validatorImpl::ready() {
}

void ocpp_remote_start_validatorImpl::shutdown() {
}

types::ocpp::RemoteStartValidationResponse
ocpp_remote_start_validatorImpl::handle_validate_remote_start(types::ocpp::RemoteStartValidationRequest& request) {
    using namespace API_types_ext;
    types::ocpp::RemoteStartValidationResponse response{types::ocpp::RemoteStartValidationStatus::Rejected, {}};
    auto source = RemoteStartValidationSource::CommunicationCheckFailed;

    if (not mod->communication_check_failed()) {
        auto reply = request_reply_handler_ms<RemoteStartValidationResponse>(
            mod->mqtt_v, mod->helper.get_topics(), to_external_api(request), "validate_remote_start",
            std::chrono::milliseconds(request.timeout_ms));
        if (auto* verdict = std::get_if<types::ocpp::RemoteStartValidationResponse>(&reply)) {
            response = std::move(*verdict);
            source = RemoteStartValidationSource::Application;
        } else if (std::get<RequestReplyFailure>(reply) == RequestReplyFailure::Timeout) {
            source = RemoteStartValidationSource::Timeout;
        } else {
            source = RemoteStartValidationSource::InvalidReply;
        }
    }

    const RemoteStartValidationOutcome outcome{request.request_id, to_external_api(response.status), source};
    mod->mqtt_v.publish(mod->helper.get_topics().everest_to_extern("remote_start_validation_outcome"),
                        serialize(outcome));
    return response;
}

void ocpp_remote_start_validatorImpl::handle_remote_start_result(types::ocpp::RemoteStartResult& result) {
    mod->mqtt_v.publish(mod->helper.get_topics().everest_to_extern("remote_start_result"),
                        API_types_ext::serialize(API_types_ext::to_external_api(result)));
}

} // namespace remote_start_validator
} // namespace module
