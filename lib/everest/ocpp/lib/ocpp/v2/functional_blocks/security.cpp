// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <ocpp/v2/functional_blocks/security.hpp>

#include <boost/algorithm/string/join.hpp>
#include <limits>

#include <ocpp/common/connectivity_manager.hpp>
#include <ocpp/common/constants.hpp>
#include <ocpp/common/ocpp_logging.hpp>
#include <ocpp/v2/ctrlr_component_variables.hpp>
#include <ocpp/v2/device_model.hpp>
#include <ocpp/v2/functional_blocks/functional_block_context.hpp>
#include <ocpp/v2/utils.hpp>

#include <ocpp/v2/messages/CertificateSigned.hpp>
#include <ocpp/v2/messages/DeleteCertificate.hpp>
#include <ocpp/v2/messages/Get15118EVCertificate.hpp>
#include <ocpp/v2/messages/GetInstalledCertificateIds.hpp>
#include <ocpp/v2/messages/InstallCertificate.hpp>
#include <ocpp/v2/messages/SecurityEventNotification.hpp>
#include <ocpp/v2/messages/SignCertificate.hpp>

constexpr std::int32_t minimum_cert_signing_wait_time_seconds = 10;

namespace ocpp::v2 {

namespace {
const CiString<20> reason_code_missing_device_model_info{"MissingDevModelInfo"};
const CiString<20> reason_code_unspecified{"Unspecified"};
const CiString<20> reason_code_unsupported_request{"UnsupportedRequest"};

StatusInfo make_status_info(const CiString<20>& reason_code, const std::string& additional_info) {
    StatusInfo status_info;
    status_info.reasonCode = reason_code;
    status_info.additionalInfo = additional_info;
    return status_info;
}
} // namespace

Security::Security(const FunctionalBlockContext& functional_block_context, MessageQueue<v2::MessageType>& message_queue,
                   MessageLogging& logging, OcspUpdaterInterface& ocsp_updater,
                   SecurityEventCallback security_event_callback) :
    context(functional_block_context),
    message_queue(message_queue),
    logging(logging),
    ocsp_updater(ocsp_updater),
    security_event_callback(security_event_callback),
    csr_attempt(1),
    next_sign_certificate_request_id(0),
    client_certificate_expiration_check_timer([this]() { this->scheduled_check_client_certificate_expiration(); }),
    v2g_certificate_expiration_check_timer([this]() { this->scheduled_check_v2g_certificate_expiration(); }) {
}

Security::~Security() {
    try {
        stop_certificate_signed_timer();
        stop_certificate_expiration_check_timers();
    } catch (...) {
        EVLOG_error << "Exception during dtor call of certificate timer stop";
        return;
    }
}

void Security::handle_message(const EnhancedMessage<MessageType>& message) {
    const auto& json_message = message.message;

    if (message.messageType == MessageType::CertificateSigned) {
        this->handle_certificate_signed_req(json_message);
    } else if (message.messageType == MessageType::SignCertificateResponse) {
        this->handle_sign_certificate_response(json_message);
    } else if (message.messageType == MessageType::GetInstalledCertificateIds) {
        this->handle_get_installed_certificate_ids_req(json_message);
    } else if (message.messageType == MessageType::InstallCertificate) {
        this->handle_install_certificate_req(json_message);
    } else if (message.messageType == MessageType::DeleteCertificate) {
        this->handle_delete_certificate_req(json_message);
    } else {
        throw MessageTypeNotImplementedException(message.messageType);
    }
}

void Security::stop_certificate_signed_timer() {
    this->certificate_signed_timer.stop();
}

Get15118EVCertificateResponse
Security::on_get_15118_ev_certificate_request(const Get15118EVCertificateRequest& request) {
    Get15118EVCertificateResponse response;

    if (!this->context.device_model
             .get_optional_value<bool>(ControllerComponentVariables::ContractCertificateInstallationEnabled)
             .value_or(false)) {
        EVLOG_warning << "Can not fulfill Get15118EVCertificateRequest because ContractCertificateInstallationEnabled "
                         "is configured as false!";
        response.status = Iso15118EVCertificateStatusEnum::Failed;
        return response;
    }

    EVLOG_debug << "Received Get15118EVCertificateRequest";
    auto future_res =
        this->context.message_dispatcher.dispatch_call_async(ocpp::Call<Get15118EVCertificateRequest>(request));

    if (future_res.wait_for(DEFAULT_WAIT_FOR_FUTURE_TIMEOUT) == std::future_status::timeout) {
        EVLOG_warning << "Waiting for Get15118EVCertificateRequest.conf future timed out!";
        response.status = Iso15118EVCertificateStatusEnum::Failed;
        return response;
    }

    const auto response_message = future_res.get();
    EVLOG_debug << "Received Get15118EVCertificateResponse";
    if (response_message.messageType != MessageType::Get15118EVCertificateResponse) {
        response.status = Iso15118EVCertificateStatusEnum::Failed;
        return response;
    }

    try {
        const ocpp::CallResult<Get15118EVCertificateResponse> call_result = response_message.message;
        return call_result.msg;
    } catch (const EnumConversionException& e) {
        EVLOG_error << "EnumConversionException during handling of Get15118EVCertificateResponse: " << e.what();
        auto call_error = CallError(response_message.uniqueId, "FormationViolation", e.what(), json({}));
        this->context.message_dispatcher.dispatch_call_error(call_error);
        return response;
    } catch (const json::exception& e) {
        EVLOG_error << "json::exception during handling of Get15118EVCertificateResponse: " << e.what();
        auto call_error = CallError(response_message.uniqueId, "FormationViolation", e.what(), json({}));
        this->context.message_dispatcher.dispatch_call_error(call_error);
        return response;
    }
}

void Security::init_certificate_expiration_check_timers() {
    // Timers started with initial delays; callback functions are supposed to re-schedule on their own!

    // Client Certificate only needs to be checked for SecurityProfile 3; if SecurityProfile changes, timers get
    // re-initialized at reconnect
    if (this->context.device_model.get_value<int>(ControllerComponentVariables::SecurityProfile) == 3) {
        this->client_certificate_expiration_check_timer.timeout(std::chrono::seconds(
            this->context.device_model
                .get_optional_value<int>(ControllerComponentVariables::ClientCertificateExpireCheckInitialDelaySeconds)
                .value_or(60)));
    }

    // V2G Certificate timer is started in any case; condition (V2GCertificateInstallationEnabled) is validated in
    // callback (ChargePoint::scheduled_check_v2g_certificate_expiration)
    this->v2g_certificate_expiration_check_timer.timeout(std::chrono::seconds(
        this->context.device_model
            .get_optional_value<int>(ControllerComponentVariables::V2GCertificateExpireCheckInitialDelaySeconds)
            .value_or(60)));
}

void Security::stop_certificate_expiration_check_timers() {
    this->client_certificate_expiration_check_timer.stop();
    this->v2g_certificate_expiration_check_timer.stop();
}

void Security::security_event_notification_req(const CiString<50>& event_type,
                                               const std::optional<CiString<255>>& tech_info,
                                               const bool triggered_internally, const bool critical,
                                               const std::optional<DateTime>& timestamp) {
    EVLOG_debug << "Sending SecurityEventNotification";
    SecurityEventNotificationRequest req;

    req.type = event_type;
    if (timestamp.has_value()) {
        req.timestamp = timestamp.value();
    } else {
        req.timestamp = DateTime();
    }
    req.techInfo = tech_info;
    this->logging.security(json(req).dump());
    if (critical) {
        const ocpp::Call<SecurityEventNotificationRequest> call(req);
        this->context.message_dispatcher.dispatch_call(call);
    }
    if (triggered_internally and this->security_event_callback != nullptr) {
        this->security_event_callback(event_type, tech_info);
    }
}

std::variant<Security::CsrInputs, StatusInfo>
Security::get_csr_inputs(const ocpp::CertificateSigningUseEnum& certificate_signing_use) const {
    std::optional<std::string> common;
    std::optional<std::string> country;
    std::optional<std::string> organization;

    if (certificate_signing_use == ocpp::CertificateSigningUseEnum::ChargingStationCertificate) {
        common = this->context.device_model.get_optional_value<std::string>(
            ControllerComponentVariables::ChargeBoxSerialNumber);
        if (!common.has_value()) {
            common = this->context.device_model.get_optional_value<std::string>(
                ControllerComponentVariables::ChargePointSerialNumber);
        }
        organization =
            this->context.device_model.get_optional_value<std::string>(ControllerComponentVariables::OrganizationName);
        country = this->context.device_model.get_optional_value<std::string>(
            ControllerComponentVariables::ISO15118CtrlrCountryName);
    } else {
        common = this->context.device_model.get_optional_value<std::string>(
            ControllerComponentVariables::ISO15118CtrlrSeccId);
        organization = this->context.device_model.get_optional_value<std::string>(
            ControllerComponentVariables::ISO15118CtrlrOrganizationName);
        country = this->context.device_model.get_optional_value<std::string>(
            ControllerComponentVariables::ISO15118CtrlrCountryName);
    }

    std::vector<std::string> missing;
    if (!common.has_value()) {
        missing.push_back("commonName");
    }
    if (!country.has_value()) {
        missing.push_back("country");
    }
    if (!organization.has_value()) {
        missing.push_back("organizationName");
    }

    if (!missing.empty()) {
        const std::string missing_inputs = "Missing " + boost::algorithm::join(missing, ", ");
        EVLOG_warning << missing_inputs << " to generate CSR";
        return make_status_info(reason_code_missing_device_model_info, missing_inputs);
    }

    return CsrInputs{common.value(), organization.value(), country.value()};
}

std::optional<StatusInfo>
Security::is_sign_certificate_possible(const ocpp::CertificateSigningUseEnum& certificate_signing_use) const {
    if (this->awaiting_certificate_signed) {
        EVLOG_warning << "Cannot send a SignCertificate.req while still waiting for CertificateSigned.req from CSMS";
        return make_status_info(reason_code_unspecified, "Awaiting CertificateSigned.req from the CSMS");
    }

    const auto csr_inputs = this->get_csr_inputs(certificate_signing_use);
    if (const auto* rejection = std::get_if<StatusInfo>(&csr_inputs)) {
        return *rejection;
    }

    return std::nullopt;
}

ocpp::CertificateSigningUseEnum
Security::to_leaf_type(const ocpp::CertificateSigningUseEnum& certificate_signing_use) const {
    return (certificate_signing_use == ocpp::CertificateSigningUseEnum::ChargingStationCertificate)
               ? client_certificate_type(this->context.device_model.get_security_policy().requested)
               : certificate_signing_use;
}

bool Security::is_client_certificate_missing() const {
    return this->context.device_model.get_value<int>(ControllerComponentVariables::SecurityProfile) == 3 and
           this->context.evse_security
                   .get_leaf_certificate_info(
                       this->to_leaf_type(ocpp::CertificateSigningUseEnum::ChargingStationCertificate))
                   .status != GetCertificateInfoStatus::Accepted;
}

void Security::cancel_security_policy_change_without_certificate() {
    if (this->context.device_model.get_security_policy().change_pending() and this->is_client_certificate_missing()) {
        this->context.connectivity_manager.cancel_security_policy_change();
    }
}

void Security::apply_security_policy() {
    if (!this->context.device_model.get_security_policy().change_pending()) {
        return;
    }
    if (this->is_client_certificate_missing()) {
        EVLOG_info << "Requesting a client certificate for the new security policy";
        if (!this->send_sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate)) {
            this->cancel_security_policy_change_without_certificate();
        }
        return;
    }
    this->message_queue.run_when_idle([this]() {
        this->context.connectivity_manager.on_security_policy_changed();
        return this->context.connectivity_manager.is_websocket_connected();
    });
}

void Security::sign_certificate_req(const ocpp::CertificateSigningUseEnum& certificate_signing_use,
                                    const bool initiated_by_trigger_message) {
    this->send_sign_certificate_req(certificate_signing_use, initiated_by_trigger_message);
}

bool Security::send_sign_certificate_req(const ocpp::CertificateSigningUseEnum& certificate_signing_use,
                                         const bool initiated_by_trigger_message) {
    if (this->awaiting_certificate_signed) {
        EVLOG_warning
            << "Not sending new SignCertificate.req because still waiting for CertificateSigned.req from CSMS";
        return false;
    }
    if (certificate_signing_use == ocpp::CertificateSigningUseEnum::V2G20Certificate and
        this->context.ocpp_version != OcppProtocolVersion::v21) {
        // e.g. a retry or queued renewal that fires after a switch to an OCPP 2.0.1 connection
        EVLOG_warning << "Not sending SignCertificate.req for V2G20Certificate, which OCPP 2.0.1 does not know";
        return false;
    }

    const auto csr_inputs_or_rejection = this->get_csr_inputs(certificate_signing_use);
    const auto* csr_inputs = std::get_if<CsrInputs>(&csr_inputs_or_rejection);
    if (csr_inputs == nullptr) {
        return false;
    }

    SignCertificateRequest req;
    bool should_use_tpm = false;

    if (certificate_signing_use == ocpp::CertificateSigningUseEnum::ChargingStationCertificate) {
        req.certificateType = ocpp::v2::CertificateSigningUseEnum::ChargingStationCertificate;
        should_use_tpm =
            this->context.device_model.get_optional_value<bool>(ControllerComponentVariables::UseTPM).value_or(false);
    } else {
        // Both SECC leaf types (ISO 15118-2 V2GCertificate, ISO 15118-20 V2G20Certificate) share the SECC key
        // store and hence the TPM setting
        req.certificateType = (certificate_signing_use == ocpp::CertificateSigningUseEnum::V2G20Certificate)
                                  ? ocpp::v2::CertificateSigningUseEnum::V2G20Certificate
                                  : ocpp::v2::CertificateSigningUseEnum::V2GCertificate;
        should_use_tpm =
            this->context.device_model.get_optional_value<bool>(ControllerComponentVariables::UseTPMSeccLeafCertificate)
                .value_or(false);
        if (this->context.ocpp_version == OcppProtocolVersion::v21) {
            // A02.FR.27: name the PKI the SECC leaf shall be issued under (2.0.1 lacks the field)
            const auto root_hash = this->get_secc_root_certificate_hash(certificate_signing_use);
            if (root_hash.has_value()) {
                req.hashRootCertificate = ocpp::evse_security_conversions::to_ocpp_v2(root_hash.value());
            }
        }
    }

    const auto leaf_type = this->to_leaf_type(certificate_signing_use);
    const auto result = this->context.evse_security.generate_certificate_signing_request(
        leaf_type, csr_inputs->country, csr_inputs->organization, csr_inputs->common_name, should_use_tpm);

    if (result.status != GetCertificateSignRequestStatus::Accepted or !result.csr.has_value()) {
        EVLOG_error << "CSR generation was unsuccessful for sign request: "
                    << ocpp::conversions::certificate_signing_use_enum_to_string(certificate_signing_use);

        std::string gen_error = "Sign certificate req failed due to:" +
                                ocpp::conversions::generate_certificate_signing_request_status_to_string(result.status);
        this->security_event_notification_req(ocpp::security_events::CSRGENERATIONFAILED,
                                              std::optional<CiString<255>>(gen_error), true, true);
        return false;
    }

    req.csr = result.csr.value();

    if (this->context.ocpp_version == OcppProtocolVersion::v21) {
        // A02.FR.24: tag the request so the resulting CertificateSigned.req can be matched to it. The 2.0.1 schema
        // does not know the field, so it is only sent on a 2.1 connection.
        req.requestId = this->next_sign_certificate_request_id;
        this->next_sign_certificate_request_id =
            (this->next_sign_certificate_request_id == std::numeric_limits<std::int32_t>::max())
                ? 0
                : this->next_sign_certificate_request_id + 1;
    }

    this->requested_certificate_signing_use = certificate_signing_use;
    this->requested_leaf_type = leaf_type;
    this->sign_certificate_request_id = req.requestId;
    this->awaiting_certificate_signed = true;

    const ocpp::Call<SignCertificateRequest> call(req);
    this->context.message_dispatcher.dispatch_call(call, initiated_by_trigger_message);
    return true;
}

void Security::handle_certificate_signed_req(Call<CertificateSignedRequest> call) {
    CertificateSignedResponse response;
    response.status = CertificateSignedStatusEnum::Rejected;

    const auto requested_signing_use = this->requested_certificate_signing_use;
    const bool request_id_matches =
        call.msg.requestId.has_value() and call.msg.requestId == this->sign_certificate_request_id;

    if (call.msg.requestId.has_value() and not request_id_matches) {
        // A02.FR.26: a CertificateSigned.req with an unknown requestId is rejected. The outstanding request (if any)
        // stays outstanding, so the CSMS can still answer it.
        EVLOG_warning << "Rejecting CertificateSigned.req with unknown requestId " << call.msg.requestId.value()
                      << (this->sign_certificate_request_id.has_value()
                              ? ", expected requestId " + std::to_string(this->sign_certificate_request_id.value())
                              : ", no SignCertificate.req with a requestId is outstanding");
        response.statusInfo = make_status_info(reason_code_unspecified, "Unknown requestId");
        const ocpp::CallResult<CertificateSignedResponse> call_result(response, call.uniqueId);
        this->context.message_dispatcher.dispatch_call_result(call_result);
        return;
    }

    const auto certificate_chain = call.msg.certificateChain.get();
    ocpp::CertificateSigningUseEnum cert_signing_use; // NOLINT(cppcoreguidelines-init-variables): initialized below

    if (!call.msg.certificateType.has_value()) {
        // The CSMS is only recommended to echo the type (A02.FR.14). Without it, the certificate answers the last
        // SignCertificate.req; the spec's "used for both connections" fallback only applies when there is none, and
        // then the CSMS client certificate is the only leaf a chain could be for that was not requested with a type.
        cert_signing_use = requested_signing_use.value_or(ocpp::CertificateSigningUseEnum::ChargingStationCertificate);
        if (requested_signing_use.has_value()) {
            EVLOG_info << "CertificateSigned.req without certificateType, installing as the requested "
                       << ocpp::conversions::certificate_signing_use_enum_to_string(cert_signing_use);
        }
    } else if (call.msg.certificateType.value() == CertificateSigningUseEnum::ChargingStationCertificate) {
        cert_signing_use = ocpp::CertificateSigningUseEnum::ChargingStationCertificate;
    } else if (call.msg.certificateType.value() == CertificateSigningUseEnum::V2G20Certificate) {
        cert_signing_use = ocpp::CertificateSigningUseEnum::V2G20Certificate;
    } else {
        cert_signing_use = ocpp::CertificateSigningUseEnum::V2GCertificate;
    }

    if (request_id_matches and requested_signing_use.has_value() and
        cert_signing_use != requested_signing_use.value()) {
        // Installing the chain under either type could leave a leaf that does not match the key or PKI it is used
        // with. The outstanding request stays outstanding, so the CSMS can still answer it correctly.
        EVLOG_warning << "Rejecting CertificateSigned.req with requestId " << call.msg.requestId.value()
                      << " and certificateType "
                      << ocpp::conversions::certificate_signing_use_enum_to_string(cert_signing_use)
                      << ", it answers a SignCertificate.req for "
                      << ocpp::conversions::certificate_signing_use_enum_to_string(requested_signing_use.value());
        response.statusInfo = make_status_info(reason_code_unspecified, "certificateType does not match requestId");
        const ocpp::CallResult<CertificateSignedResponse> call_result(response, call.uniqueId);
        this->context.message_dispatcher.dispatch_call_result(call_result);
        return;
    }

    const bool is_requested_type = requested_signing_use == cert_signing_use and this->requested_leaf_type.has_value();
    const auto leaf_type = is_requested_type ? this->requested_leaf_type.value() : this->to_leaf_type(cert_signing_use);

    this->reset_certificate_signing_state();
    this->certificate_signed_timer.stop();

    const bool is_secc_leaf = (cert_signing_use == ocpp::CertificateSigningUseEnum::V2GCertificate) or
                              (cert_signing_use == ocpp::CertificateSigningUseEnum::V2G20Certificate);

    const auto result = this->context.evse_security.update_leaf_certificate(certificate_chain, leaf_type);

    if (result == ocpp::InstallCertificateResult::Accepted) {
        response.status = CertificateSignedStatusEnum::Accepted;
        // For SECC (V2G / V2G20) certificates, also trigger an OCSP cache update
        if (is_secc_leaf) {
            this->ocsp_updater.trigger_ocsp_cache_update();
        }
    }

    // Trigger a symlink update for V2G certificates
    if ((cert_signing_use == ocpp::CertificateSigningUseEnum::V2GCertificate) and
        this->context.device_model.get_optional_value<bool>(ControllerComponentVariables::UpdateCertificateSymlinks)
            .value_or(false)) {
        this->context.evse_security.update_certificate_links(cert_signing_use);
    }

    const ocpp::CallResult<CertificateSignedResponse> call_result(response, call.uniqueId);
    this->context.message_dispatcher.dispatch_call_result(call_result);

    if (result != ocpp::InstallCertificateResult::Accepted) {
        this->security_event_notification_req("InvalidChargingStationCertificate",
                                              ocpp::conversions::install_certificate_result_to_string(result), true,
                                              true);
        if (cert_signing_use == ocpp::CertificateSigningUseEnum::ChargingStationCertificate) {
            this->cancel_security_policy_change_without_certificate();
        }
    }

    // reconnect with new certificate if valid and security profile is 3
    if (response.status == CertificateSignedStatusEnum::Accepted and
        cert_signing_use == ocpp::CertificateSigningUseEnum::ChargingStationCertificate and
        this->context.device_model.get_value<int>(ControllerComponentVariables::SecurityProfile) == 3) {
        this->message_queue.run_when_idle([this]() {
            this->context.connectivity_manager.on_charging_station_certificate_changed();
            return this->context.connectivity_manager.is_websocket_connected();
        });

        const auto& security_event = ocpp::security_events::RECONFIGURATIONOFSECURITYPARAMETERS;
        const std::string tech_info = "Changed charging station certificate";
        this->security_event_notification_req(CiString<50>(security_event), CiString<255>(tech_info), true,
                                              utils::is_critical(security_event));
    }

    this->request_queued_secc_renewal();
}

void Security::handle_sign_certificate_response(CallResult<SignCertificateResponse> call_result) {
    if (!this->awaiting_certificate_signed) {
        EVLOG_warning
            << "Received SignCertificate.conf while not awaiting a CertificateSigned.req . This should not happen.";
        return;
    }

    if (call_result.msg.status == GenericStatusEnum::Accepted) {
        // set timer waiting for certificate signed
        const auto cert_signing_wait_minimum =
            this->context.device_model.get_optional_value<int>(ControllerComponentVariables::CertSigningWaitMinimum);
        const auto cert_signing_repeat_times =
            this->context.device_model.get_optional_value<int>(ControllerComponentVariables::CertSigningRepeatTimes);

        if (!cert_signing_wait_minimum.has_value()) {
            EVLOG_warning << "No CertSigningWaitMinimum is configured, will not attempt to retry SignCertificate.req "
                             "in case CSMS doesn't send CertificateSigned.req";
            this->stop_awaiting_certificate_signed();
            return;
        }
        if (!cert_signing_repeat_times.has_value()) {
            EVLOG_warning << "No CertSigningRepeatTimes is configured, will not attempt to retry SignCertificate.req "
                             "in case CSMS doesn't send CertificateSigned.req";
            this->stop_awaiting_certificate_signed();
            return;
        }

        if (this->csr_attempt > cert_signing_repeat_times.value()) {
            this->certificate_signed_timer.stop();
            this->stop_awaiting_certificate_signed();
            if (this->requested_certificate_signing_use ==
                ocpp::CertificateSigningUseEnum::ChargingStationCertificate) {
                this->cancel_security_policy_change_without_certificate();
            }
            return;
        }
        const int retry_backoff_seconds = clamp_to<int>(
            static_cast<double>(std::max(minimum_cert_signing_wait_time_seconds, cert_signing_wait_minimum.value())) *
            std::pow(2, std::max(0, this->csr_attempt - 1))); // first wait = CertSigningWaitMinimum * 2^0
        this->certificate_signed_timer.timeout(
            [this]() {
                if (!this->awaiting_certificate_signed) {
                    return;
                }
                EVLOG_info << "Did not receive CertificateSigned.req in time. Will retry with SignCertificate.req";
                const auto certificate_signing_use = this->requested_certificate_signing_use.value();
                this->csr_attempt++;
                this->awaiting_certificate_signed = false;
                if (!this->send_sign_certificate_req(certificate_signing_use)) {
                    // not sent: the previous request stays the one a CertificateSigned.req answers
                    this->csr_attempt = 1;
                    if (certificate_signing_use == ocpp::CertificateSigningUseEnum::ChargingStationCertificate) {
                        this->cancel_security_policy_change_without_certificate();
                    }
                }
            },
            std::chrono::seconds(retry_backoff_seconds));
    } else {
        const bool client_certificate_rejected =
            this->requested_certificate_signing_use == ocpp::CertificateSigningUseEnum::ChargingStationCertificate;
        this->reset_certificate_signing_state();
        EVLOG_warning << "SignCertificate.req has not been accepted by CSMS";
        if (client_certificate_rejected) {
            this->cancel_security_policy_change_without_certificate();
        }
        this->request_queued_secc_renewal();
    }
}

namespace {
// ISO 15118-2 Table F.1 puts the V2G root on secp256r1, ISO 15118-20 Table B.5 on secp521r1 or Ed448, so a root of
// the other generation can never issue the requested SECC leaf. A root of unknown key algorithm is kept.
bool root_can_issue(const ocpp::CertificateHashDataChain& root,
                    const ocpp::CertificateSigningUseEnum& certificate_signing_use) {
    if (!root.publicKeyAlgorithm.has_value()) {
        return true;
    }
    const bool v2g20_root = root.publicKeyAlgorithm == "secp521r1" or root.publicKeyAlgorithm == "ED448";
    return v2g20_root == (certificate_signing_use == ocpp::CertificateSigningUseEnum::V2G20Certificate);
}
} // namespace

std::optional<ocpp::CertificateHashDataType>
Security::get_secc_root_certificate_hash(const ocpp::CertificateSigningUseEnum& certificate_signing_use) {
    auto roots = this->context.evse_security.get_installed_certificates({CertificateType::V2GRootCertificate});
    const auto installed_root_count = roots.size();
    roots.erase(std::remove_if(roots.begin(), roots.end(),
                               [&](const auto& root) { return !root_can_issue(root, certificate_signing_use); }),
                roots.end());
    if (roots.empty()) {
        EVLOG_info << "None of the " << installed_root_count << " installed V2G roots can issue a "
                   << ocpp::conversions::certificate_signing_use_enum_to_string(certificate_signing_use)
                   << " leaf, leaving the PKI choice to the CSMS (no hashRootCertificate)";
        return std::nullopt;
    }

    // Renewal: the leaf's chain identifies the root. The OCSP hash data of every chain element carries the hashes of
    // its issuer's name and key; for the topmost element that is the root, and a self-signed root's own hash data
    // holds the same two hashes.
    const auto leaf = this->context.evse_security.get_leaf_certificate_info(certificate_signing_use, true);
    if (leaf.status == GetCertificateInfoStatus::Accepted and leaf.info.has_value()) {
        for (const auto& chain_element : leaf.info->ocsp) {
            for (const auto& root : roots) {
                if (root.certificateHashData.issuerNameHash == chain_element.hash.issuerNameHash and
                    root.certificateHashData.issuerKeyHash == chain_element.hash.issuerKeyHash) {
                    return root.certificateHashData;
                }
            }
        }
    }

    // Initial provisioning (or a leaf under a root that is no longer installed): only unambiguous with one root
    if (roots.size() == 1) {
        return roots.front().certificateHashData;
    }
    EVLOG_info << roots.size() << " eligible V2G roots installed and none identified as the issuer of the "
               << ocpp::conversions::certificate_signing_use_enum_to_string(certificate_signing_use)
               << " leaf, leaving the PKI choice to the CSMS (no hashRootCertificate)";
    return std::nullopt;
}

void Security::reset_certificate_signing_state() {
    this->requested_certificate_signing_use = std::nullopt;
    this->requested_leaf_type = std::nullopt;
    this->sign_certificate_request_id = std::nullopt;
    this->stop_awaiting_certificate_signed();
}

void Security::stop_awaiting_certificate_signed() {
    this->awaiting_certificate_signed = false;
    this->csr_attempt = 1;
}

void Security::handle_get_installed_certificate_ids_req(Call<GetInstalledCertificateIdsRequest> call) {
    EVLOG_debug << "Received GetInstalledCertificateIdsRequest with messageId: " << call.uniqueId;
    GetInstalledCertificateIdsResponse response;

    const auto msg = call.msg;

    // prepare argument for getRootCertificate
    std::vector<ocpp::CertificateType> certificate_types;
    if (msg.certificateType.has_value()) {
        certificate_types = ocpp::evse_security_conversions::from_ocpp_v2(msg.certificateType.value());
    } else {
        certificate_types.push_back(CertificateType::CSMSRootCertificate);
        certificate_types.push_back(CertificateType::MFRootCertificate);
        certificate_types.push_back(CertificateType::MORootCertificate);
        certificate_types.push_back(CertificateType::V2GCertificateChain);
        certificate_types.push_back(CertificateType::V2GRootCertificate);
    }

    // retrieve installed certificates
    const auto certificate_hash_data_chains = this->context.evse_security.get_installed_certificates(certificate_types);

    // convert the common type back to the v2 type(s) for the response
    std::vector<CertificateHashDataChain> certificate_hash_data_chain_v2;
    certificate_hash_data_chain_v2.reserve(certificate_hash_data_chains.size());
    for (const auto& certificate_hash_data_chain_entry : certificate_hash_data_chains) {
        certificate_hash_data_chain_v2.push_back(
            ocpp::evse_security_conversions::to_ocpp_v2(certificate_hash_data_chain_entry));
    }

    if (certificate_hash_data_chain_v2.empty()) {
        response.status = GetInstalledCertificateStatusEnum::NotFound;
    } else {
        response.certificateHashDataChain = certificate_hash_data_chain_v2;
        response.status = GetInstalledCertificateStatusEnum::Accepted;
    }

    const ocpp::CallResult<GetInstalledCertificateIdsResponse> call_result(response, call.uniqueId);
    this->context.message_dispatcher.dispatch_call_result(call_result);
}

void Security::handle_install_certificate_req(Call<InstallCertificateRequest> call) {
    EVLOG_debug << "Received InstallCertificateRequest with messageId: " << call.uniqueId;

    const auto msg = call.msg;
    InstallCertificateResponse response;

    if (auto refusal = check_certificate_install_allowed(msg.certificateType); refusal.has_value()) {
        response.status = InstallCertificateStatusEnum::Rejected;
        response.statusInfo = std::move(refusal);
    } else {
        const auto result = this->context.evse_security.install_ca_certificate(
            msg.certificate.get(), ocpp::evse_security_conversions::from_ocpp_v2(msg.certificateType));
        response.status = ocpp::evse_security_conversions::to_ocpp_v2(result);
        if (response.status == InstallCertificateStatusEnum::Accepted) {
            const auto& security_event = ocpp::security_events::RECONFIGURATIONOFSECURITYPARAMETERS;
            const std::string tech_info =
                "Installed certificate: " + conversions::install_certificate_use_enum_to_string(msg.certificateType);
            this->security_event_notification_req(CiString<50>(security_event), CiString<255>(tech_info), true,
                                                  utils::is_critical(security_event));
        }
    }
    const ocpp::CallResult<InstallCertificateResponse> call_result(response, call.uniqueId);
    this->context.message_dispatcher.dispatch_call_result(call_result);
}

void Security::handle_delete_certificate_req(Call<DeleteCertificateRequest> call) {
    EVLOG_debug << "Received DeleteCertificateRequest with messageId: " << call.uniqueId;

    const auto msg = call.msg;
    DeleteCertificateResponse response;

    const auto certificate_hash_data = ocpp::evse_security_conversions::from_ocpp_v2(msg.certificateHashData);

    const auto status = this->context.evse_security.delete_certificate(certificate_hash_data);

    response.status = ocpp::evse_security_conversions::to_ocpp_v2(status);

    if (response.status == DeleteCertificateStatusEnum::Accepted) {
        const auto& security_event = ocpp::security_events::RECONFIGURATIONOFSECURITYPARAMETERS;
        const std::string tech_info =
            "Deleted certificate with serial number: " + msg.certificateHashData.serialNumber.get();
        this->security_event_notification_req(CiString<50>(security_event), CiString<255>(tech_info), true,
                                              utils::is_critical(security_event));
    }

    const ocpp::CallResult<DeleteCertificateResponse> call_result(response, call.uniqueId);
    this->context.message_dispatcher.dispatch_call_result(call_result);
}

std::optional<StatusInfo> Security::check_certificate_install_allowed(InstallCertificateUseEnum cert_type) const {
    if (cert_type == InstallCertificateUseEnum::OEMRootCertificate) {
        // FIXME: Implement OEMRootCertificate. Refused independently of the security profile, because the conversion
        // towards evse_security has no OEM equivalent and throws.
        return make_status_info(reason_code_unsupported_request, "OEMRootCertificateInstallationNotSupported");
    }

    const int security_profile =
        this->context.device_model.get_value<int>(ControllerComponentVariables::SecurityProfile);

    if (security_profile > 1) {
        return std::nullopt;
    }

    switch (cert_type) {
    case InstallCertificateUseEnum::CSMSRootCertificate:
        if (!this->context.device_model
                 .get_optional_value<bool>(ControllerComponentVariables::AllowCSMSRootCertInstallWithUnsecureConnection)
                 .value_or(true)) {
            return make_status_info(reason_code_unspecified,
                                    "CSMSRootCertificateInstallationNotAllowedWithUnsecureConnection");
        }
        return std::nullopt;
    case InstallCertificateUseEnum::ManufacturerRootCertificate:
        if (!this->context.device_model
                 .get_optional_value<bool>(ControllerComponentVariables::AllowMFRootCertInstallWithUnsecureConnection)
                 .value_or(true)) {
            return make_status_info(reason_code_unspecified,
                                    "ManufacturerRootCertificateInstallationNotAllowedWithUnsecureConnection");
        }
        return std::nullopt;
    case InstallCertificateUseEnum::MORootCertificate:
    case InstallCertificateUseEnum::V2GRootCertificate:
        return std::nullopt;
    case InstallCertificateUseEnum::OEMRootCertificate:
        break; // handled above
    }
    // Unknown certificate types stay refused, as they were before.
    return make_status_info(reason_code_unsupported_request, "CertificateTypeNotSupported");
}

void Security::scheduled_check_client_certificate_expiration() {
    EVLOG_info << "Checking if CSMS client certificate has expired";
    const int expiry_days_count = this->context.evse_security.get_leaf_expiry_days_count(
        this->to_leaf_type(ocpp::CertificateSigningUseEnum::ChargingStationCertificate));
    if (expiry_days_count < 30) {
        EVLOG_info << "CSMS client certificate is invalid in " << expiry_days_count
                   << " days. Requesting new certificate with certificate signing request";
        this->sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate);
    } else {
        EVLOG_info << "CSMS client certificate is still valid.";
    }

    this->client_certificate_expiration_check_timer.interval(std::chrono::seconds(
        this->context.device_model
            .get_optional_value<int>(ControllerComponentVariables::ClientCertificateExpireCheckIntervalSeconds)
            .value_or(12 * 60 * 60)));
}

bool Security::v2g20_certificate_installation_enabled() const {
    // The ISO 15118-20 SECC leaf (TLS 1.3, secp521r1) is requested with the OCPP 2.1 certificateType
    // V2G20Certificate, which a 2.0.1 CSMS does not know. ISO15118Ctrlr.V2GCertificateInstallationEnabled governs
    // use cases A02 and A03 for both SECC leafs.
    return this->context.ocpp_version == OcppProtocolVersion::v21 and
           this->context.device_model
               .get_optional_value<bool>(ControllerComponentVariables::V2GCertificateInstallationEnabled)
               .value_or(false);
}

bool Security::renew_secc_certificate_if_due(const ocpp::CertificateSigningUseEnum& certificate_signing_use) {
    const auto name = ocpp::conversions::certificate_signing_use_enum_to_string(certificate_signing_use);
    EVLOG_info << "Checking if " << name << " has expired";
    // 0 also when no leaf of that type is installed yet, so the initial certificate is requested the same way
    const int expiry_days_count = this->context.evse_security.get_leaf_expiry_days_count(certificate_signing_use);
    if (expiry_days_count >= 30) {
        EVLOG_info << name << " is still valid.";
        return false;
    }
    EVLOG_info << name << " is invalid in " << expiry_days_count
               << " days. Requesting new certificate with certificate signing request";
    return this->send_sign_certificate_req(certificate_signing_use);
}

void Security::check_secc_certificates_expiration() {
    if (!this->context.device_model
             .get_optional_value<bool>(ControllerComponentVariables::V2GCertificateInstallationEnabled)
             .value_or(false)) {
        if (this->context.device_model.get_optional_value<bool>(ControllerComponentVariables::PnCEnabled)
                .value_or(false)) {
            EVLOG_warning << "PnC is enabled but V2G certificate installation is not, so no certificate expiration "
                             "check is performed.";
        }
        return;
    }

    if (!this->v2g20_certificate_installation_enabled()) {
        this->renew_secc_certificate_if_due(ocpp::CertificateSigningUseEnum::V2GCertificate);
        return;
    }

    // The ISO 15118-2 and ISO 15118-20 SECC leafs are renewed independently. Only one SignCertificate.req can be
    // outstanding at a time, so the second one is queued until the CSMS has answered the first. When the CSMS may
    // still answer the first (no retries configured or retries exhausted), the second waits for the next check
    // instead; the leaf that goes first alternates, so that a leaf the CSMS never issues cannot starve the other.
    const auto first = this->check_v2g20_leaf_first ? ocpp::CertificateSigningUseEnum::V2G20Certificate
                                                    : ocpp::CertificateSigningUseEnum::V2GCertificate;
    const auto second = this->check_v2g20_leaf_first ? ocpp::CertificateSigningUseEnum::V2GCertificate
                                                     : ocpp::CertificateSigningUseEnum::V2G20Certificate;
    this->check_v2g20_leaf_first = !this->check_v2g20_leaf_first;
    // queued before the first request is sent, as the CSMS may answer it before this returns
    this->queued_secc_renewal = second;
    if (this->renew_secc_certificate_if_due(first)) {
        return;
    }
    this->queued_secc_renewal.reset();
    this->renew_secc_certificate_if_due(second);
}

void Security::request_queued_secc_renewal() {
    if (!this->queued_secc_renewal.has_value()) {
        return;
    }
    const auto certificate_signing_use = this->queued_secc_renewal.value();
    this->queued_secc_renewal.reset();
    this->renew_secc_certificate_if_due(certificate_signing_use);
}

void Security::scheduled_check_v2g_certificate_expiration() {
    this->check_secc_certificates_expiration();

    this->v2g_certificate_expiration_check_timer.interval(std::chrono::seconds(
        this->context.device_model
            .get_optional_value<int>(ControllerComponentVariables::V2GCertificateExpireCheckIntervalSeconds)
            .value_or(12 * 60 * 60)));
}

} // namespace ocpp::v2
