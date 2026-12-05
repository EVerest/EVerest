// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <ocpp/v2/functional_blocks/remote_transaction_control.hpp>

#include <ocpp/common/connectivity_manager.hpp>
#include <ocpp/v2/ctrlr_component_variables.hpp>
#include <ocpp/v2/device_model.hpp>
#include <ocpp/v2/evse_manager.hpp>
#include <ocpp/v2/functional_blocks/functional_block_context.hpp>

#include <ocpp/v2/functional_blocks/availability.hpp>
#include <ocpp/v2/functional_blocks/firmware_update.hpp>
#include <ocpp/v2/functional_blocks/meter_values.hpp>
#include <ocpp/v2/functional_blocks/provisioning.hpp>
#include <ocpp/v2/functional_blocks/reservation.hpp>
#include <ocpp/v2/functional_blocks/security.hpp>
#include <ocpp/v2/functional_blocks/smart_charging.hpp>
#include <ocpp/v2/functional_blocks/transaction.hpp>

#include <ocpp/v2/messages/LogStatusNotification.hpp>
#include <ocpp/v2/messages/RequestStartTransaction.hpp>
#include <ocpp/v2/messages/RequestStopTransaction.hpp>
#include <ocpp/v2/messages/SetChargingProfile.hpp>
#include <ocpp/v2/messages/TriggerMessage.hpp>
#include <ocpp/v2/messages/UnlockConnector.hpp>

namespace ocpp::v2 {
namespace {
///
/// \brief Check if one of the connectors of the evse is available (both connectors faulted or unavailable or on of
///        the connectors occupied).
/// \param evse Evse to check.
/// \return True if at least one connector is not faulted or unavailable.
///
bool is_evse_connector_available(const EvseInterface& evse) {
    if (evse.has_active_transaction()) {
        // If an EV is connected and has no authorization yet then the status is 'Occupied' and the
        // RemoteStartRequest should still be accepted. So this is the 'occupied' check instead.
        return false;
    }

    const std::uint32_t connectors = evse.get_number_of_connectors();
    for (std::uint32_t i = 1; i <= connectors; ++i) {
        const ConnectorStatusEnum status =
            evse.get_connector(static_cast<std::int32_t>(i))->get_effective_connector_status();

        // At least one of the connectors is available / not faulted.
        if (status != ConnectorStatusEnum::Faulted and status != ConnectorStatusEnum::Unavailable) {
            return true;
        }
    }

    // Connectors are faulted or unavailable.
    return false;
}
} // namespace

RemoteTransactionControl::RemoteTransactionControl(
    const FunctionalBlockContext& functional_block_context, TransactionInterface& transaction,
    SmartChargingInterface* smart_charging, MeterValuesInterface& meter_values, AvailabilityInterface& availability,
    FirmwareUpdateInterface& firmware_update, SecurityInterface& security, ReservationInterface* reservation,
    ProvisioningInterface& provisioning, UnlockConnectorCallback unlock_connector_callback,
    RemoteStartTransactionCallback remote_start_transaction_callback,
    std::optional<ValidateRemoteStartCallback> validate_remote_start_callback,
    std::optional<RemoteStartResponseCallback> remote_start_response_callback,
    StopTransactionCallback stop_transaction_callback, std::atomic<RegistrationStatusEnum>& registration_status,
    std::atomic<UploadLogStatusEnum>& upload_log_status, std::atomic<std::int32_t>& upload_log_status_id) :
    context(functional_block_context),
    transaction(transaction),
    smart_charging(smart_charging),
    meter_values(meter_values),
    availability(availability),
    firmware_update(firmware_update),
    security(security),
    reservation(reservation),
    provisioning(provisioning),
    unlock_connector_callback(unlock_connector_callback),
    remote_start_transaction_callback(remote_start_transaction_callback),
    validate_remote_start_callback(std::move(validate_remote_start_callback)),
    remote_start_response_callback(std::move(remote_start_response_callback)),
    stop_transaction_callback(stop_transaction_callback),
    registration_status(registration_status),
    upload_log_status(upload_log_status),
    upload_log_status_id(upload_log_status_id) {
}

void RemoteTransactionControl::handle_message(const ocpp::EnhancedMessage<MessageType>& message) {
    const auto& json_message = message.message;

    if (message.messageType == MessageType::RequestStartTransaction) {
        this->handle_remote_start_transaction_request(json_message);
    } else if (message.messageType == MessageType::RequestStopTransaction) {
        this->handle_remote_stop_transaction_request(json_message);
    } else if (message.messageType == MessageType::UnlockConnector) {
        this->handle_unlock_connector(json_message);
    } else if (message.messageType == MessageType::TriggerMessage) {
        this->handle_trigger_message(json_message);
    } else {
        throw MessageTypeNotImplementedException(message.messageType);
    }
}

void RemoteTransactionControl::handle_unlock_connector(Call<UnlockConnectorRequest> call) {
    const UnlockConnectorRequest& msg = call.msg;
    UnlockConnectorResponse unlock_response;

    EVSE evse;
    evse.id = msg.evseId;
    evse.connectorId = msg.connectorId;

    if (this->context.evse_manager.is_valid_evse(evse)) {
        if (!this->context.evse_manager.get_evse(msg.evseId).has_active_transaction()) {
            unlock_response = unlock_connector_callback(msg.evseId, msg.connectorId);
        } else {
            unlock_response.status = UnlockStatusEnum::OngoingAuthorizedTransaction;
        }
    } else {
        unlock_response.status = UnlockStatusEnum::UnknownConnector;
    }

    const ocpp::CallResult<UnlockConnectorResponse> call_result(unlock_response, call.uniqueId);
    this->context.message_dispatcher.dispatch_call_result(call_result);
}

void RemoteTransactionControl::handle_remote_start_transaction_request(Call<RequestStartTransactionRequest> call) {
    auto msg = call.msg;

    RequestStartTransactionResponse response;
    response.status = RequestStartStopStatusEnum::Rejected;

    const bool is_smart_charging_enabled =
        this->smart_charging != nullptr and
        this->context.device_model.get_optional_value<bool>(ControllerComponentVariables::SmartChargingCtrlrEnabled)
            .value_or(false);

    // Check if evse id is given.
    if (msg.evseId.has_value()) {
        const std::int32_t evse_id = msg.evseId.value();
        const auto& evse = this->context.evse_manager.get_evse(evse_id);

        // F01.FR.23: Faulted or unavailable. F01.FR.24 / F02.FR.25: Occupied. Send rejected.
        const bool available = is_evse_connector_available(evse);

        // When available but there was a reservation for another token id or group token id:
        //    send rejected (F01.FR.21 & F01.FR.22)
        const ocpp::ReservationCheckStatus reservation_status =
            is_evse_reserved_for_other(evse, call.msg.idToken, call.msg.groupIdToken);

        const bool is_reserved = (reservation_status == ocpp::ReservationCheckStatus::ReservedForOtherToken);

        if (!available or is_reserved) {
            // Note: we only support TxStartPoint PowerPathClosed, so we did not implement starting a
            // transaction first (and send TransactionEventRequest (eventType = Started). Only if a transaction
            // is authorized, a TransactionEventRequest will be sent. Because of this, F01.FR.13 is not
            // implemented as well, because in the current situation, this is an impossible state. (TODO: when
            // more TxStartPoints are supported, add implementation for F01.FR.13 as well).
            EVLOG_info << "Remote start transaction requested, but connector is not available or reserved.";
        } else {
            // F02: No active transaction yet and there is an available connector, so just send 'accepted'.
            response.status = RequestStartStopStatusEnum::Accepted;
        }

        const bool has_tx_profile =
            is_smart_charging_enabled and msg.chargingProfile.has_value() and
            msg.chargingProfile.value().chargingProfilePurpose == ChargingProfilePurposeEnum::TxProfile;

        // F01.FR.26 If a Charging Station with support for Smart Charging receives a
        // RequestStartTransactionRequest with an invalid ChargingProfile: The Charging Station SHALL respond
        // with RequestStartTransactionResponse with status = Rejected and optionally with reasonCode =
        // "InvalidProfile" or "InvalidSchedule".
        std::optional<ChargingProfile> validated_profile;
        if (response.status == RequestStartStopStatusEnum::Accepted and has_tx_profile) {
            validated_profile = msg.chargingProfile.value();
            const auto validation_result = this->smart_charging->conform_and_validate_profile_for_add(
                validated_profile.value(), evse_id, AddChargingProfileSource::RequestStartTransactionRequest);
            if (validation_result != ProfileValidationResultEnum::Valid) {
                EVLOG_info << "Remote start transaction requested with an invalid charging profile: "
                           << conversions::profile_validation_result_to_string(validation_result);
                response.status = RequestStartStopStatusEnum::Rejected;
                response.statusInfo = StatusInfo();
                response.statusInfo->reasonCode =
                    conversions::profile_validation_result_to_reason_code(validation_result);
                response.statusInfo->additionalInfo =
                    conversions::profile_validation_result_to_string(validation_result);
            }
        }

        if (response.status == RequestStartStopStatusEnum::Accepted and
            !this->is_remote_start_validated(msg, response)) {
            response.status = RequestStartStopStatusEnum::Rejected;
        }

        if (response.status == RequestStartStopStatusEnum::Accepted and validated_profile.has_value()) {
            const auto add_profile_response = this->smart_charging->add_profile(validated_profile.value(), evse_id,
                                                                                ChargingLimitSourceEnumStringType::CSO);
            if (add_profile_response.status != ChargingProfileStatusEnum::Accepted) {
                EVLOG_error << "Remote start transaction rejected, its charging profile could not be stored: "
                            << (add_profile_response.statusInfo.has_value()
                                    ? add_profile_response.statusInfo.value().reasonCode.get()
                                    : "Unspecified");
                response.status = RequestStartStopStatusEnum::Rejected;
                response.statusInfo = add_profile_response.statusInfo;
            }
        }

        if (response.status == RequestStartStopStatusEnum::Accepted) {
            this->transaction.set_remote_start_id_for_evse(evse_id, msg.idToken, msg.remoteStartId);
        }
    } else {
        // F01.FR.07 RequestStartTransactionRequest does not contain an evseId. Accept the request when at least
        // one evse can start a new transaction. The token and remote start id are stored for evse id 0, meaning
        // 'all evse id's': the first transaction event with a matching id token will get trigger reason
        // 'RemoteStart' and the remote start id, regardless of the evse the transaction starts on.
        if (is_smart_charging_enabled and msg.chargingProfile.has_value()) {
            // A charging profile can not be validated and applied without knowing the evse.
            EVLOG_warning << "No evse id given. Can not remote start transaction with a charging profile.";
        } else {
            for (const auto& evse : this->context.evse_manager) {
                const bool is_reserved = is_evse_reserved_for_other(evse, msg.idToken, msg.groupIdToken) ==
                                         ocpp::ReservationCheckStatus::ReservedForOtherToken;

                if (is_evse_connector_available(evse) and !is_reserved) {
                    response.status = RequestStartStopStatusEnum::Accepted;
                    break;
                }
            }

            if (response.status == RequestStartStopStatusEnum::Rejected) {
                response.statusInfo = StatusInfo{
                    "NoEvseAvailable",
                    " RequestStartTransactionRequest requested without providing an EVSE, but no EVSE is available."};
                EVLOG_info << "Remote start transaction requested without evse id, but no evse is available.";
            } else if (this->is_remote_start_validated(msg, response)) {
                this->transaction.set_remote_start_id_for_evse(0, msg.idToken, msg.remoteStartId);
            } else {
                response.status = RequestStartStopStatusEnum::Rejected;
            }
        }
    }

    if (response.status == RequestStartStopStatusEnum::Accepted) {
        response.status = this->remote_start_transaction_callback(
            msg, this->context.device_model.get_value<bool>(ControllerComponentVariables::AuthorizeRemoteStart));
    }

    const ocpp::CallResult<RequestStartTransactionResponse> call_result(response, call.uniqueId);
    this->context.message_dispatcher.dispatch_call_result(call_result);

    if (this->remote_start_response_callback.has_value()) {
        this->remote_start_response_callback.value()(msg, response);
    }
}

void RemoteTransactionControl::handle_remote_stop_transaction_request(Call<RequestStopTransactionRequest> call) {
    const auto msg = call.msg;

    RequestStopTransactionResponse response;
    std::optional<std::int32_t> evseid = this->context.evse_manager.get_transaction_evseid(msg.transactionId);

    if (evseid.has_value()) {
        // F03.FR.07: send 'accepted' if there was an ongoing transaction with the given transaction id
        response.status = this->stop_transaction_callback(evseid.value(), ReasonEnum::Remote);
    } else {
        // F03.FR.08: send 'rejected' if there was no ongoing transaction with the given transaction id
        response.status = RequestStartStopStatusEnum::Rejected;
    }

    const ocpp::CallResult<RequestStopTransactionResponse> call_result(response, call.uniqueId);
    this->context.message_dispatcher.dispatch_call_result(call_result);
}

void RemoteTransactionControl::handle_trigger_message(Call<TriggerMessageRequest> call) {
    const TriggerMessageRequest& msg = call.msg;
    TriggerMessageResponse response;
    EvseInterface* evse_ptr = nullptr;

    response.status = TriggerMessageStatusEnum::Rejected;

    if (msg.evse.has_value()) {
        const std::int32_t evse_id = msg.evse.value().id;
        evse_ptr = &this->context.evse_manager.get_evse(evse_id);
    }

    // F06.FR.04: First send the TriggerMessageResponse before sending the requested message
    //            so we split the functionality to be able to determine if we need to respond first.
    switch (msg.requestedMessage) {
    case MessageTriggerEnum::BootNotification:
        // F06.FR.17: Respond with rejected in case registration status is already accepted
        if (this->registration_status != RegistrationStatusEnum::Accepted) {
            response.status = TriggerMessageStatusEnum::Accepted;
        }
        break;

    case MessageTriggerEnum::LogStatusNotification:
    case MessageTriggerEnum::Heartbeat:
    case MessageTriggerEnum::FirmwareStatusNotification:
        response.status = TriggerMessageStatusEnum::Accepted;
        break;

    case MessageTriggerEnum::MeterValues:
        if (msg.evse.has_value()) {
            if (evse_ptr != nullptr and utils::meter_value_has_any_measurand(
                                            evse_ptr->get_meter_value(),
                                            utils::get_measurands_vec(this->context.device_model.get_value<std::string>(
                                                ControllerComponentVariables::AlignedDataMeasurands)))) {
                response.status = TriggerMessageStatusEnum::Accepted;
            }
        } else {
            const auto measurands = utils::get_measurands_vec(
                this->context.device_model.get_value<std::string>(ControllerComponentVariables::AlignedDataMeasurands));
            for (auto& evse : this->context.evse_manager) {
                if (utils::meter_value_has_any_measurand(evse.get_meter_value(), measurands)) {
                    response.status = TriggerMessageStatusEnum::Accepted;
                    break;
                }
            }
        }
        break;

    case MessageTriggerEnum::TransactionEvent:
        if (msg.evse.has_value()) {
            if (evse_ptr != nullptr and evse_ptr->has_active_transaction()) {
                response.status = TriggerMessageStatusEnum::Accepted;
            }
        } else {
            for (const auto& evse : this->context.evse_manager) {
                if (evse.has_active_transaction()) {
                    response.status = TriggerMessageStatusEnum::Accepted;
                    break;
                }
            }
        }
        break;

    case MessageTriggerEnum::StatusNotification:
        if (msg.evse.has_value() and msg.evse.value().connectorId.has_value()) {
            const std::int32_t connector_id = msg.evse.value().connectorId.value();
            if (evse_ptr != nullptr and connector_id > 0 and connector_id <= evse_ptr->get_number_of_connectors()) {
                response.status = TriggerMessageStatusEnum::Accepted;
            }
        } else {
            // F06.FR.12: Reject if evse or connectorId is ommited
        }
        break;

    case MessageTriggerEnum::SignChargingStationCertificate: {
        const auto rejection =
            this->security.is_sign_certificate_possible(ocpp::CertificateSigningUseEnum::ChargingStationCertificate);
        if (rejection.has_value()) {
            EVLOG_warning << "CSMS requested SignChargingStationCertificate but the SignCertificate.req cannot be sent "
                             "right now, so the TriggerMessage is rejected: "
                          << rejection->reasonCode.get();
            response.status = TriggerMessageStatusEnum::Rejected;
            response.statusInfo = rejection;
        } else {
            response.status = TriggerMessageStatusEnum::Accepted;
        }
        break;
    }
    case MessageTriggerEnum::SignV2GCertificate:
    case MessageTriggerEnum::SignV2G20Certificate: {
        const bool v2g20 = (msg.requestedMessage == MessageTriggerEnum::SignV2G20Certificate);
        const auto trigger_name = v2g20 ? "SignV2G20Certificate" : "SignV2GCertificate";
        const auto certificate_signing_use =
            v2g20 ? ocpp::CertificateSigningUseEnum::V2G20Certificate : ocpp::CertificateSigningUseEnum::V2GCertificate;

        if (!this->context.device_model
                 .get_optional_value<bool>(ControllerComponentVariables::V2GCertificateInstallationEnabled)
                 .value_or(false)) {
            EVLOG_warning << "CSMS requested " << trigger_name
                          << " but V2GCertificateInstallationEnabled is configured as "
                             "false, so the TriggerMessage is rejected!";
            response.status = TriggerMessageStatusEnum::Rejected;
            StatusInfo status_info;
            status_info.reasonCode = "NotEnabled";
            status_info.additionalInfo = "V2GCertificateInstallationEnabled is false";
            response.statusInfo = status_info;
            break;
        }

        // The ISO 15118-20 SECC leaf exists on OCPP 2.1 only
        if (v2g20 and !this->security.v2g20_certificate_installation_enabled()) {
            EVLOG_warning << "CSMS requested SignV2G20Certificate on a connection that is not OCPP 2.1, so the "
                             "TriggerMessage is rejected!";
            response.status = TriggerMessageStatusEnum::Rejected;
            StatusInfo status_info;
            status_info.reasonCode = "NotSupported";
            status_info.additionalInfo = "V2G20Certificate requires OCPP 2.1";
            response.statusInfo = status_info;
            break;
        }

        const auto rejection = this->security.is_sign_certificate_possible(certificate_signing_use);
        if (rejection.has_value()) {
            EVLOG_warning << "CSMS requested " << trigger_name
                          << " but the SignCertificate.req cannot be sent right now, "
                             "so the TriggerMessage is rejected: "
                          << rejection->reasonCode.get();
            response.status = TriggerMessageStatusEnum::Rejected;
            response.statusInfo = rejection;
        } else {
            response.status = TriggerMessageStatusEnum::Accepted;
        }
        break;
    }
        // TODO:
        // PublishFirmwareStatusNotification
        // SignCombinedCertificate

    case MessageTriggerEnum::PublishFirmwareStatusNotification:
    case MessageTriggerEnum::SignCombinedCertificate:
    case MessageTriggerEnum::CustomTrigger:
        response.status = TriggerMessageStatusEnum::NotImplemented;
        break;
    }

    const ocpp::CallResult<TriggerMessageResponse> call_result(response, call.uniqueId);
    this->context.message_dispatcher.dispatch_call_result(call_result);

    if (response.status != TriggerMessageStatusEnum::Accepted) {
        return;
    }

    auto send_evse_message = [&](std::function<void(std::int32_t evse_id, EvseInterface & evse)> send) {
        if (evse_ptr != nullptr) {
            send(msg.evse.value().id, *evse_ptr);
        } else {
            for (auto& evse : this->context.evse_manager) {
                send(evse.get_id(), evse);
            }
        }
    };

    switch (msg.requestedMessage) {
    case MessageTriggerEnum::BootNotification:
        this->provisioning.boot_notification_req(BootReasonEnum::Triggered);
        break;

    case MessageTriggerEnum::MeterValues: {
        auto send_meter_value = [&](std::int32_t evse_id, EvseInterface& evse) {
            const auto meter_value =
                this->meter_values.get_latest_meter_value_filtered(evse.get_meter_value(), ReadingContextEnum::Trigger,
                                                                   ControllerComponentVariables::AlignedDataMeasurands);

            if (!meter_value.sampledValue.empty()) {
                this->meter_values.meter_values_req(evse_id, std::vector<ocpp::v2::MeterValue>(1, meter_value), true);
            }
        };
        send_evse_message(send_meter_value);
    } break;

    case MessageTriggerEnum::TransactionEvent: {
        auto send_transaction = [&](std::int32_t /*evse_id*/, EvseInterface& evse) {
            if (!evse.has_active_transaction()) {
                return;
            }

            const auto meter_value = this->meter_values.get_latest_meter_value_filtered(
                evse.get_meter_value(), ReadingContextEnum::Trigger,
                ControllerComponentVariables::SampledDataTxUpdatedMeasurands);

            std::optional<std::vector<MeterValue>> opt_meter_value;
            if (!meter_value.sampledValue.empty()) {
                opt_meter_value.emplace(1, meter_value);
            }
            const auto& enhanced_transaction = evse.get_transaction();
            this->transaction.transaction_event_req(
                TransactionEventEnum::Updated, DateTime(), enhanced_transaction->get_transaction(),
                TriggerReasonEnum::Trigger, enhanced_transaction->get_seq_no(), std::nullopt, std::nullopt,
                std::nullopt, opt_meter_value, std::nullopt,
                !this->context.connectivity_manager.is_websocket_connected(), std::nullopt, true);
        };
        send_evse_message(send_transaction);
    } break;

    case MessageTriggerEnum::StatusNotification:
        if (evse_ptr != nullptr and msg.evse.value().connectorId.has_value()) {
            this->context.component_state_manager.send_status_notification_single_connector(
                msg.evse.value().id, msg.evse.value().connectorId.value());
        }
        break;

    case MessageTriggerEnum::Heartbeat:
        this->availability.heartbeat_req(true);
        break;

    case MessageTriggerEnum::LogStatusNotification: {
        LogStatusNotificationRequest request;
        if (this->upload_log_status == UploadLogStatusEnum::Uploading) {
            request.status = UploadLogStatusEnum::Uploading;
            request.requestId = this->upload_log_status_id;
        } else {
            request.status = UploadLogStatusEnum::Idle;
        }

        const ocpp::Call<LogStatusNotificationRequest> call(request);
        this->context.message_dispatcher.dispatch_call(call, true);
    } break;

    case MessageTriggerEnum::FirmwareStatusNotification: {
        this->firmware_update.on_firmware_status_notification_request();
    } break;

    case MessageTriggerEnum::SignChargingStationCertificate: {
        this->security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate, true);
    } break;

    case MessageTriggerEnum::SignV2GCertificate: {
        this->security.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2GCertificate, true);
    } break;

    case MessageTriggerEnum::SignV2G20Certificate: {
        this->security.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2G20Certificate, true);
    } break;

    case MessageTriggerEnum::PublishFirmwareStatusNotification:
    case MessageTriggerEnum::SignCombinedCertificate:
    case MessageTriggerEnum::CustomTrigger:
        EVLOG_error << "Sent a TriggerMessageResponse::Accepted while not following up with a message";
        break;
    }
}

bool RemoteTransactionControl::is_remote_start_validated(const RequestStartTransactionRequest& request,
                                                         RequestStartTransactionResponse& response) const {
    if (!this->validate_remote_start_callback.has_value()) {
        return true;
    }
    const auto result = this->validate_remote_start_callback.value()(request);
    if (result.status == RequestStartStopStatusEnum::Accepted) {
        return true;
    }
    EVLOG_info << "Remote start transaction rejected by the validate_remote_start_callback"
               << (result.status_info.has_value() ? ": " + result.status_info.value().reasonCode.get() : "");
    response.statusInfo = result.status_info;
    return false;
}

ReservationCheckStatus
RemoteTransactionControl::is_evse_reserved_for_other(const EvseInterface& evse, const IdToken& id_token,
                                                     const std::optional<IdToken>& group_id_token) const {
    if (this->reservation != nullptr) {
        return this->reservation->is_evse_reserved_for_other(evse, id_token, group_id_token);
    }

    return ReservationCheckStatus::NotReserved;
}

} // namespace ocpp::v2
