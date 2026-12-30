// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <atomic>
#include <future>
#include <optional>
#include <vector>

#include <component_state_manager_mock.hpp>
#include <connectivity_manager_mock.hpp>
#include <device_model_test_helper.hpp>
#include <evse_manager_fake.hpp>
#include <evse_security_mock.hpp>
#include <message_dispatcher_mock.hpp>
#include <mocks/database_handler_mock.hpp>

#include <ocpp/v2/ctrlr_component_variables.hpp>
#include <ocpp/v2/device_model.hpp>
#include <ocpp/v2/functional_blocks/availability.hpp>
#include <ocpp/v2/functional_blocks/firmware_update.hpp>
#include <ocpp/v2/functional_blocks/functional_block_context.hpp>
#include <ocpp/v2/functional_blocks/security.hpp>
#include <ocpp/v2/messages/Get15118EVCertificate.hpp>
#include <ocpp/v2/messages/UpdateFirmware.hpp>

using namespace ocpp;
using namespace ocpp::v2;
using ::testing::_;
using ::testing::NiceMock;
using ::testing::Return;

namespace {

class AvailabilityMock : public AvailabilityInterface {
public:
    MOCK_METHOD(void, handle_message, (const ocpp::EnhancedMessage<MessageType>&), (override));
    MOCK_METHOD(void, status_notification_req, (std::int32_t, std::int32_t, ConnectorStatusEnum, bool), (override));
    MOCK_METHOD(void, heartbeat_req, (bool), (override));
    MOCK_METHOD(void, handle_scheduled_change_availability_requests, (std::int32_t), (override));
    MOCK_METHOD(void, set_scheduled_change_availability_requests, (std::int32_t, AvailabilityChange), (override));
    MOCK_METHOD(void, drop_non_persistent_scheduled_changes, (), (override));
    MOCK_METHOD(void, set_heartbeat_timer_interval, (const std::chrono::seconds&), (override));
    MOCK_METHOD(void, stop_heartbeat_timer, (), (override));
    MOCK_METHOD(ChangeAvailabilityResponse, change_availability_req, (bool&, const ChangeAvailabilityRequest&),
                (override));
    MOCK_METHOD(void, action_change_availability_req,
                (bool, const ChangeAvailabilityRequest&, const ChangeAvailabilityResponse&), (override));
};

class SecurityMock : public SecurityInterface {
public:
    MOCK_METHOD(void, handle_message, (const ocpp::EnhancedMessage<MessageType>&), (override));
    MOCK_METHOD(void, security_event_notification_req,
                (const CiString<50>&, const std::optional<CiString<255>>&, bool, bool, const std::optional<DateTime>&),
                (override));
    MOCK_METHOD(void, sign_certificate_req, (const ocpp::CertificateSigningUseEnum&, bool), (override));
    MOCK_METHOD(std::optional<StatusInfo>, is_sign_certificate_possible, (const ocpp::CertificateSigningUseEnum&),
                (const, override));
    MOCK_METHOD(void, stop_certificate_signed_timer, (), (override));
    MOCK_METHOD(bool, v2g20_certificate_installation_enabled, (), (const, override));
    MOCK_METHOD(void, init_certificate_expiration_check_timers, (), (override));
    MOCK_METHOD(void, stop_certificate_expiration_check_timers, (), (override));
    MOCK_METHOD(Get15118EVCertificateResponse, on_get_15118_ev_certificate_request,
                (const Get15118EVCertificateRequest&), (override));
};

// L01.FR.13: with the DeferFirmwareDownloadDuringTransaction gate enabled and a transaction active,
// the download itself must be deferred (DownloadScheduled) until the last transaction ends. With the
// gate off (default) the download starts immediately, keeping TC_L_14/TC_L_15 behavior unchanged.
class FirmwareUpdateDeferredDownloadTest : public ::testing::Test {
protected:
    DeviceModelTestHelper dm_helper;
    DeviceModel* dm{nullptr};

    NiceMock<MockMessageDispatcher> mock_dispatcher;
    NiceMock<ocpp::ConnectivityManagerMock> connectivity_manager;
    std::unique_ptr<EvseManagerFake> evse_manager;
    NiceMock<DatabaseHandlerMock> db_handler;
    ocpp::EvseSecurityMock evse_security;
    NiceMock<ComponentStateManagerMock> component_state_manager;
    std::atomic<OcppProtocolVersion> ocpp_version{OcppProtocolVersion::v201};

    NiceMock<AvailabilityMock> availability;
    NiceMock<SecurityMock> security;
    std::atomic<RegistrationStatusEnum> registration_status{RegistrationStatusEnum::Accepted};

    std::unique_ptr<FunctionalBlockContext> fb_context;
    std::unique_ptr<FirmwareUpdate> firmware_update;

    std::vector<UpdateFirmwareRequest> callback_invocations;
    std::vector<json> dispatched_calls;
    std::vector<json> dispatched_call_results;
    UpdateFirmwareStatusEnum callback_response_status{UpdateFirmwareStatusEnum::Accepted};

    FirmwareUpdateDeferredDownloadTest() : dm_helper() {
        dm = dm_helper.get_device_model();
        evse_manager = std::make_unique<EvseManagerFake>(1);

        fb_context =
            std::make_unique<FunctionalBlockContext>(mock_dispatcher, *dm, connectivity_manager, *evse_manager,
                                                     db_handler, evse_security, component_state_manager, ocpp_version);

        ON_CALL(mock_dispatcher, dispatch_call(_, _)).WillByDefault([this](const json& call, bool) {
            this->dispatched_calls.push_back(call);
        });
        ON_CALL(mock_dispatcher, dispatch_call_async(_, _)).WillByDefault([this](const json& call, bool) {
            this->dispatched_calls.push_back(call);
            return std::promise<ocpp::EnhancedMessage<MessageType>>().get_future();
        });
        ON_CALL(mock_dispatcher, dispatch_call_result(_)).WillByDefault([this](const json& call_result) {
            this->dispatched_call_results.push_back(call_result);
        });

        firmware_update = std::make_unique<FirmwareUpdate>(
            *fb_context, availability, security,
            [this](const UpdateFirmwareRequest& request) {
                this->callback_invocations.push_back(request);
                UpdateFirmwareResponse response;
                response.status = this->callback_response_status;
                return response;
            },
            std::nullopt, registration_status);
    }

    void enable_defer_download_gate() {
        const auto& cv = ControllerComponentVariables::DeferFirmwareDownloadDuringTransaction;
        ASSERT_EQ(dm->set_value(cv.component, cv.variable.value(), AttributeEnum::Actual, "true", "test", true),
                  SetVariableStatusEnum::Accepted);
    }

    void disable_defer_download_gate() {
        const auto& cv = ControllerComponentVariables::DeferFirmwareDownloadDuringTransaction;
        ASSERT_EQ(dm->set_value(cv.component, cv.variable.value(), AttributeEnum::Actual, "false", "test", true),
                  SetVariableStatusEnum::Accepted);
    }

    void start_transaction() {
        evse_manager->open_transaction(1, "test-transaction");
        ON_CALL(*evse_manager, any_transaction_active(_)).WillByDefault(Return(true));
    }

    void end_transaction() {
        auto& mock = evse_manager->get_mock(1);
        EXPECT_CALL(mock, has_active_transaction()).WillRepeatedly(Return(false));
        ON_CALL(*evse_manager, any_transaction_active(_)).WillByDefault(Return(false));
    }

    ocpp::EnhancedMessage<MessageType> make_update_firmware_message(std::int32_t request_id) {
        UpdateFirmwareRequest request;
        request.requestId = request_id;
        request.firmware.location = "https://firmware.example.com/firmware.bin";
        request.firmware.retrieveDateTime = ocpp::DateTime("2024-01-01T00:00:00Z");
        ocpp::Call<UpdateFirmwareRequest> call(request);
        ocpp::EnhancedMessage<MessageType> enhanced_message;
        enhanced_message.messageType = MessageType::UpdateFirmware;
        enhanced_message.message = call;
        return enhanced_message;
    }

    ocpp::EnhancedMessage<MessageType> make_update_firmware_message_with_cert(std::int32_t request_id) {
        UpdateFirmwareRequest request;
        request.requestId = request_id;
        request.firmware.location = "https://firmware.example.com/firmware.bin";
        request.firmware.retrieveDateTime = ocpp::DateTime("2024-01-01T00:00:00Z");
        request.firmware.signingCertificate = "invalid-cert";
        ocpp::Call<UpdateFirmwareRequest> call(request);
        ocpp::EnhancedMessage<MessageType> enhanced_message;
        enhanced_message.messageType = MessageType::UpdateFirmware;
        enhanced_message.message = call;
        return enhanced_message;
    }

    std::vector<json> firmware_status_notifications() const {
        std::vector<json> result;
        for (const auto& call : dispatched_calls) {
            if (call.at(CALL_ACTION) == "FirmwareStatusNotification") {
                result.push_back(call.at(CALL_PAYLOAD));
            }
        }
        return result;
    }

    std::vector<UpdateFirmwareStatusEnum> update_firmware_response_statuses() const {
        std::vector<UpdateFirmwareStatusEnum> result;
        for (const auto& call_result : dispatched_call_results) {
            result.push_back(call_result.at(CALLRESULT_PAYLOAD).get<UpdateFirmwareResponse>().status);
        }
        return result;
    }
};

TEST_F(FirmwareUpdateDeferredDownloadTest, InstalledWaitsForRegistrationAndIsSentOnce) {
    registration_status = RegistrationStatusEnum::Pending;
    EXPECT_CALL(security, security_event_notification_req(CiString<50>("FirmwareUpdated"), _, true, true, _)).Times(1);
    firmware_update->on_firmware_update_status_notification(42, FirmwareStatusEnum::Installed);
    EXPECT_TRUE(firmware_status_notifications().empty());
    dispatched_calls.clear();

    registration_status = RegistrationStatusEnum::Accepted;
    firmware_update->on_registration_accepted();
    const auto notifications = firmware_status_notifications();
    ASSERT_EQ(notifications.size(), 1);
    EXPECT_EQ(notifications.front().at("status"), "Installed");
    EXPECT_EQ(notifications.front().at("requestId"), 42);

    firmware_update->on_registration_accepted();
    EXPECT_EQ(firmware_status_notifications().size(), 1);
}

TEST_F(FirmwareUpdateDeferredDownloadTest, LatestStatusIsSentAfterRegistration) {
    registration_status = RegistrationStatusEnum::Rejected;
    firmware_update->on_firmware_update_status_notification(41, FirmwareStatusEnum::Installing);
    firmware_update->on_firmware_update_status_notification(42, FirmwareStatusEnum::Installed);
    EXPECT_TRUE(firmware_status_notifications().empty());
    dispatched_calls.clear();

    registration_status = RegistrationStatusEnum::Accepted;
    firmware_update->on_registration_accepted();
    const auto notifications = firmware_status_notifications();
    ASSERT_EQ(notifications.size(), 1);
    EXPECT_EQ(notifications.front().at("status"), "Installed");
    EXPECT_EQ(notifications.front().at("requestId"), 42);
}

TEST_F(FirmwareUpdateDeferredDownloadTest, StatusAfterRegistrationIsSentImmediately) {
    firmware_update->on_firmware_update_status_notification(43, FirmwareStatusEnum::Installed);
    const auto notifications = firmware_status_notifications();
    ASSERT_EQ(notifications.size(), 1);
    EXPECT_EQ(notifications.front().at("status"), "Installed");
    EXPECT_EQ(notifications.front().at("requestId"), 43);
    firmware_update->on_registration_accepted();
    EXPECT_EQ(firmware_status_notifications().size(), 1);
}

TEST_F(FirmwareUpdateDeferredDownloadTest, GateOnTransactionActiveDefersDownload) {
    enable_defer_download_gate();
    start_transaction();

    EXPECT_CALL(availability, set_scheduled_change_availability_requests(1, _)).Times(1);
    firmware_update->handle_message(make_update_firmware_message(150));

    EXPECT_TRUE(callback_invocations.empty());
    const auto notifications = firmware_status_notifications();
    ASSERT_EQ(notifications.size(), 1);
    EXPECT_EQ(notifications.at(0).at("status"), "DownloadScheduled");
    EXPECT_EQ(notifications.at(0).at("requestId"), 150);
}

TEST_F(FirmwareUpdateDeferredDownloadTest, DeferredDownloadStartsWhenLastTransactionEnds) {
    enable_defer_download_gate();
    start_transaction();
    firmware_update->handle_message(make_update_firmware_message(150));
    ASSERT_TRUE(callback_invocations.empty());

    end_transaction();
    firmware_update->on_transaction_finished();

    ASSERT_EQ(callback_invocations.size(), 1);
    EXPECT_EQ(callback_invocations.at(0).requestId, 150);

    // Deferred request must fire exactly once.
    firmware_update->on_transaction_finished();
    EXPECT_EQ(callback_invocations.size(), 1);
}

TEST_F(FirmwareUpdateDeferredDownloadTest, DeferredDownloadWaitsWhileTransactionStillActive) {
    enable_defer_download_gate();
    start_transaction();
    firmware_update->handle_message(make_update_firmware_message(150));

    // Another transaction is still active, so the download must stay deferred.
    firmware_update->on_transaction_finished();
    EXPECT_TRUE(callback_invocations.empty());
}

TEST_F(FirmwareUpdateDeferredDownloadTest, GateOffTransactionActiveDownloadsImmediately) {
    disable_defer_download_gate();
    start_transaction();
    firmware_update->handle_message(make_update_firmware_message(150));

    ASSERT_EQ(callback_invocations.size(), 1);
    EXPECT_EQ(callback_invocations.at(0).requestId, 150);
    EXPECT_TRUE(firmware_status_notifications().empty());
}

TEST_F(FirmwareUpdateDeferredDownloadTest, GateOnNoTransactionDownloadsImmediately) {
    enable_defer_download_gate();
    firmware_update->handle_message(make_update_firmware_message(150));

    ASSERT_EQ(callback_invocations.size(), 1);
    EXPECT_EQ(callback_invocations.at(0).requestId, 150);
    EXPECT_TRUE(firmware_status_notifications().empty());
}

TEST_F(FirmwareUpdateDeferredDownloadTest, SupersedingRequestCancelsDeferredWhileStillCharging) {
    // L01.FR.24: the second request cancels the deferred one, so it is answered AcceptedCanceled rather than
    // Accepted. It is itself deferred, because a transaction is still active.
    enable_defer_download_gate();
    start_transaction();
    firmware_update->handle_message(make_update_firmware_message(150));
    firmware_update->handle_message(make_update_firmware_message(151));

    ASSERT_EQ(update_firmware_response_statuses().size(), 2);
    EXPECT_EQ(update_firmware_response_statuses().at(0), UpdateFirmwareStatusEnum::Accepted);
    EXPECT_EQ(update_firmware_response_statuses().at(1), UpdateFirmwareStatusEnum::AcceptedCanceled);

    end_transaction();
    firmware_update->on_transaction_finished();

    // Only the superseding request proceeds.
    ASSERT_EQ(callback_invocations.size(), 1);
    EXPECT_EQ(callback_invocations.at(0).requestId, 151);

    std::size_t old_request_notifications = 0;
    for (const auto& notification : firmware_status_notifications()) {
        if (notification.contains("requestId") and notification.at("requestId") == 150) {
            old_request_notifications++;
        }
    }
    // No DownloadFailed is sent for the canceled request: the spec makes it optional, and it would restore
    // connectors that the re-deferral immediately disables again.
    EXPECT_EQ(old_request_notifications, 1);
}

TEST_F(FirmwareUpdateDeferredDownloadTest, SupersedingRequestCancelsDeferredAfterTransactionEnded) {
    // Same cancellation, but the superseding request arrives once charging has stopped, so it is not deferred and
    // goes straight to the callback. The response must still report the cancellation.
    enable_defer_download_gate();
    start_transaction();
    firmware_update->handle_message(make_update_firmware_message(150));

    end_transaction();
    firmware_update->handle_message(make_update_firmware_message(151));

    ASSERT_EQ(callback_invocations.size(), 1);
    EXPECT_EQ(callback_invocations.at(0).requestId, 151);
    ASSERT_EQ(update_firmware_response_statuses().size(), 2);
    EXPECT_EQ(update_firmware_response_statuses().at(1), UpdateFirmwareStatusEnum::AcceptedCanceled);
}

TEST_F(FirmwareUpdateDeferredDownloadTest, FirstRequestIsAcceptedNotCanceled) {
    // Guard against reporting a cancellation when there was nothing to cancel.
    enable_defer_download_gate();
    start_transaction();
    firmware_update->handle_message(make_update_firmware_message(150));

    ASSERT_EQ(update_firmware_response_statuses().size(), 1);
    EXPECT_EQ(update_firmware_response_statuses().at(0), UpdateFirmwareStatusEnum::Accepted);
}

TEST_F(FirmwareUpdateDeferredDownloadTest, SupersedingRequestRejectedByCallbackKeepsRejection) {
    // A cancellation must not upgrade a rejection into AcceptedCanceled.
    enable_defer_download_gate();
    start_transaction();
    firmware_update->handle_message(make_update_firmware_message(150));

    end_transaction();
    callback_response_status = UpdateFirmwareStatusEnum::Rejected;
    firmware_update->handle_message(make_update_firmware_message(151));

    ASSERT_EQ(update_firmware_response_statuses().size(), 2);
    EXPECT_EQ(update_firmware_response_statuses().at(1), UpdateFirmwareStatusEnum::Rejected);
}

TEST_F(FirmwareUpdateDeferredDownloadTest, DeferredRejectedOnFinishSendsDownloadFailed) {
    enable_defer_download_gate();
    start_transaction();
    firmware_update->handle_message(make_update_firmware_message(150));
    ASSERT_TRUE(callback_invocations.empty());

    // The callback rejects the deferred request when it is finally released.
    callback_response_status = UpdateFirmwareStatusEnum::Rejected;
    end_transaction();
    firmware_update->on_transaction_finished();

    ASSERT_EQ(callback_invocations.size(), 1);
    bool download_failed_seen = false;
    for (const auto& notification : firmware_status_notifications()) {
        if (notification.at("status") == "DownloadFailed" and notification.contains("requestId") and
            notification.at("requestId") == 150) {
            download_failed_seen = true;
        }
    }
    EXPECT_TRUE(download_failed_seen);
}

TEST_F(FirmwareUpdateDeferredDownloadTest, InvalidCertSupersedingRequestLeavesDeferredIntact) {
    ON_CALL(evse_security, verify_certificate(_, testing::An<const ocpp::LeafCertificateType&>()))
        .WillByDefault(Return(ocpp::CertificateValidationResult::InvalidSignature));

    enable_defer_download_gate();
    start_transaction();
    firmware_update->handle_message(make_update_firmware_message(150));

    // A superseding request with an invalid signing certificate is rejected and must not disturb
    // the already deferred request.
    firmware_update->handle_message(make_update_firmware_message_with_cert(151));

    end_transaction();
    firmware_update->on_transaction_finished();

    ASSERT_EQ(callback_invocations.size(), 1);
    EXPECT_EQ(callback_invocations.at(0).requestId, 150);
}

TEST_F(FirmwareUpdateDeferredDownloadTest, AcceptedRequestResetsCycleStateButRejectedRequestDoesNot) {
    firmware_update->on_firmware_update_status_notification(1, FirmwareStatusEnum::Installing);
    ASSERT_EQ(firmware_status_notifications().size(), 1);

    callback_response_status = UpdateFirmwareStatusEnum::Rejected;
    EXPECT_CALL(availability, drop_non_persistent_scheduled_changes()).Times(0);
    firmware_update->handle_message(make_update_firmware_message(2));
    firmware_update->on_firmware_update_status_notification(1, FirmwareStatusEnum::Installing);
    EXPECT_EQ(firmware_status_notifications().size(), 1);

    callback_response_status = UpdateFirmwareStatusEnum::Accepted;
    EXPECT_CALL(availability, drop_non_persistent_scheduled_changes());
    firmware_update->handle_message(make_update_firmware_message(3));
    firmware_update->on_firmware_update_status_notification(3, FirmwareStatusEnum::Installing);
    EXPECT_EQ(firmware_status_notifications().size(), 2);
}

TEST_F(FirmwareUpdateDeferredDownloadTest, InstallScheduledQueuesBusyEvseAsNonPersistent) {
    auto& evse = evse_manager->get_mock(1);
    ON_CALL(*evse_manager, any_transaction_active(_)).WillByDefault(Return(true));
    ON_CALL(evse, has_active_transaction()).WillByDefault(Return(true));

    EXPECT_CALL(availability, set_scheduled_change_availability_requests(1, _))
        .WillOnce([](std::int32_t, const AvailabilityChange& change) {
            EXPECT_FALSE(change.persist);
            EXPECT_EQ(change.request.operationalStatus, OperationalStatusEnum::Inoperative);
        });

    firmware_update->on_firmware_update_status_notification(1, FirmwareStatusEnum::InstallScheduled, true);
}

TEST_F(FirmwareUpdateDeferredDownloadTest, IdleRestoresConnectorsAndDropsPendingChanges) {
    auto& evse = evse_manager->get_mock(1);
    ON_CALL(evse, get_number_of_connectors()).WillByDefault(Return(1));
    firmware_update->on_firmware_update_status_notification(-1, FirmwareStatusEnum::Downloading);

    EXPECT_CALL(evse, restore_connector_operative_status(1));
    EXPECT_CALL(availability, drop_non_persistent_scheduled_changes());

    firmware_update->on_firmware_update_status_notification(-1, FirmwareStatusEnum::Idle);
}

TEST_F(FirmwareUpdateDeferredDownloadTest, InstallScheduledDisablesConnectorsWhileRegistrationPending) {
    registration_status = RegistrationStatusEnum::Pending;
    auto& evse = evse_manager->get_mock(1);
    ON_CALL(evse, get_number_of_connectors()).WillByDefault(Return(1));

    EXPECT_CALL(evse, set_connector_operative_status(1, OperationalStatusEnum::Inoperative, false));

    firmware_update->on_firmware_update_status_notification(1, FirmwareStatusEnum::InstallScheduled, true);
    EXPECT_TRUE(firmware_status_notifications().empty());
}

TEST_F(FirmwareUpdateDeferredDownloadTest, LocalUnsignedCycleDisablesConnectorsAtDownloaded) {
    auto& evse = evse_manager->get_mock(1);
    ON_CALL(evse, get_number_of_connectors()).WillByDefault(Return(1));

    EXPECT_CALL(evse, set_connector_operative_status(1, OperationalStatusEnum::Inoperative, false));

    firmware_update->on_firmware_update_status_notification(-1, FirmwareStatusEnum::Downloading);
    firmware_update->on_firmware_update_status_notification(-1, FirmwareStatusEnum::Downloaded);
}

class FirmwareUpdateConnectorAvailabilityTest : public FirmwareUpdateDeferredDownloadTest {
protected:
    Availability real_availability{*fb_context, std::nullopt, [this]() {
                                       if (this->firmware_update_with_availability != nullptr) {
                                           this->firmware_update_with_availability->on_all_connectors_unavailable();
                                       }
                                   }};
    std::function<UpdateFirmwareResponse(const UpdateFirmwareRequest&)> update_callback;
    std::unique_ptr<FirmwareUpdate> firmware_update_with_availability;
    testing::MockFunction<void()> all_connectors_unavailable;

    FirmwareUpdateConnectorAvailabilityTest() {
        ON_CALL(evse_manager->get_mock(1), get_number_of_connectors()).WillByDefault(Return(1));
        ON_CALL(component_state_manager, get_evse_individual_operational_status(_))
            .WillByDefault(Return(OperationalStatusEnum::Operative));
        ON_CALL(component_state_manager, get_connector_individual_operational_status(_, _))
            .WillByDefault(Return(OperationalStatusEnum::Operative));
        update_callback = [](const UpdateFirmwareRequest&) {
            UpdateFirmwareResponse response;
            response.status = UpdateFirmwareStatusEnum::Accepted;
            return response;
        };
        firmware_update_with_availability = std::make_unique<FirmwareUpdate>(
            *fb_context, real_availability, security,
            [this](const UpdateFirmwareRequest& request) { return this->update_callback(request); },
            all_connectors_unavailable.AsStdFunction(), registration_status);
    }
};

TEST_F(FirmwareUpdateConnectorAvailabilityTest, CsmsScheduledInoperativeSurvivesFirmwareCycle) {
    auto& evse = evse_manager->get_mock(1);
    start_transaction();

    ChangeAvailabilityRequest request;
    request.operationalStatus = OperationalStatusEnum::Inoperative;
    request.evse = EVSE{1};
    bool transaction_active = false;
    const auto response = real_availability.change_availability_req(transaction_active, request);
    ASSERT_EQ(response.status, ChangeAvailabilityStatusEnum::Scheduled);

    firmware_update_with_availability->on_firmware_update_status_notification(1, FirmwareStatusEnum::SignatureVerified);
    firmware_update_with_availability->on_firmware_update_status_notification(1,
                                                                              FirmwareStatusEnum::InstallationFailed);

    end_transaction();
    EXPECT_CALL(evse, set_evse_operative_status(OperationalStatusEnum::Inoperative, true));
    real_availability.handle_scheduled_change_availability_requests(1);
}

TEST_F(FirmwareUpdateConnectorAvailabilityTest, CsmsScheduledConnectorInoperativeSurvivesFirmwareCycle) {
    auto& evse = evse_manager->get_mock(1);
    start_transaction();

    ChangeAvailabilityRequest request;
    request.operationalStatus = OperationalStatusEnum::Inoperative;
    EVSE connector;
    connector.id = 1;
    connector.connectorId = 1;
    request.evse = connector;
    bool transaction_active = false;
    const auto response = real_availability.change_availability_req(transaction_active, request);
    ASSERT_EQ(response.status, ChangeAvailabilityStatusEnum::Scheduled);

    firmware_update_with_availability->on_firmware_update_status_notification(1, FirmwareStatusEnum::SignatureVerified);
    firmware_update_with_availability->on_firmware_update_status_notification(1,
                                                                              FirmwareStatusEnum::InstallationFailed);

    end_transaction();
    EXPECT_CALL(evse, set_connector_operative_status(1, OperationalStatusEnum::Inoperative, true));
    real_availability.handle_scheduled_change_availability_requests(1);
}

TEST_F(FirmwareUpdateConnectorAvailabilityTest, AcceptedRequestRearmsNotificationOfUnfinishedUpdate) {
    update_callback = [this](const UpdateFirmwareRequest& request) {
        this->firmware_update_with_availability->on_firmware_update_status_notification(
            request.requestId, FirmwareStatusEnum::Downloading);
        UpdateFirmwareResponse response;
        response.status = UpdateFirmwareStatusEnum::Accepted;
        return response;
    };

    EXPECT_CALL(all_connectors_unavailable, Call()).Times(1);
    firmware_update_with_availability->on_firmware_update_status_notification(1, FirmwareStatusEnum::InstallScheduled,
                                                                              true);
    testing::Mock::VerifyAndClearExpectations(&all_connectors_unavailable);

    firmware_update_with_availability->handle_message(make_update_firmware_message(2));
    EXPECT_CALL(all_connectors_unavailable, Call()).Times(1);
    firmware_update_with_availability->on_firmware_update_status_notification(2, FirmwareStatusEnum::Downloaded);
}

TEST_F(FirmwareUpdateConnectorAvailabilityTest, AcceptedRequestRestoresConnectorsOfUnfinishedUpdate) {
    auto& evse = evse_manager->get_mock(1);
    EXPECT_CALL(all_connectors_unavailable, Call()).Times(testing::AnyNumber());
    firmware_update_with_availability->on_firmware_update_status_notification(1, FirmwareStatusEnum::InstallScheduled,
                                                                              true);

    EXPECT_CALL(evse, restore_connector_operative_status(1));
    firmware_update_with_availability->handle_message(make_update_firmware_message(2));
}

TEST_F(FirmwareUpdateConnectorAvailabilityTest, StatusPublishedFromUpdateCallbackIsClassifiedByItsRequest) {
    auto& evse = evse_manager->get_mock(1);
    EXPECT_CALL(all_connectors_unavailable, Call()).Times(testing::AnyNumber());
    update_callback = [this](const UpdateFirmwareRequest& request) {
        this->firmware_update_with_availability->on_firmware_update_status_notification(request.requestId,
                                                                                        FirmwareStatusEnum::Downloaded);
        UpdateFirmwareResponse response;
        response.status = UpdateFirmwareStatusEnum::Accepted;
        return response;
    };

    EXPECT_CALL(evse, set_connector_operative_status(1, OperationalStatusEnum::Inoperative, false));
    firmware_update_with_availability->handle_message(make_update_firmware_message(7));
}

TEST_F(FirmwareUpdateConnectorAvailabilityTest, StatusPublishedFromUpdateCallbackIsKept) {
    update_callback = [this](const UpdateFirmwareRequest& request) {
        this->firmware_update_with_availability->on_firmware_update_status_notification(
            request.requestId, FirmwareStatusEnum::Downloading);
        UpdateFirmwareResponse response;
        response.status = UpdateFirmwareStatusEnum::Accepted;
        return response;
    };

    firmware_update_with_availability->handle_message(make_update_firmware_message(7));
    dispatched_calls.clear();
    firmware_update_with_availability->on_firmware_status_notification_request();

    const auto notifications = firmware_status_notifications();
    ASSERT_EQ(notifications.size(), 1);
    EXPECT_EQ(notifications.front().at("status"), "Downloading");
}

TEST_F(FirmwareUpdateConnectorAvailabilityTest, InoperativeBeforeInstallDoesNotUseUpNotification) {
    start_transaction();
    ChangeAvailabilityRequest request;
    request.operationalStatus = OperationalStatusEnum::Inoperative;
    request.evse = EVSE{1};
    bool transaction_active = false;
    ASSERT_EQ(real_availability.change_availability_req(transaction_active, request).status,
              ChangeAvailabilityStatusEnum::Scheduled);

    EXPECT_CALL(all_connectors_unavailable, Call()).Times(0);
    firmware_update_with_availability->on_firmware_update_status_notification(-1, FirmwareStatusEnum::Downloading);
    end_transaction();
    real_availability.handle_scheduled_change_availability_requests(1);
    testing::Mock::VerifyAndClearExpectations(&all_connectors_unavailable);

    EXPECT_CALL(all_connectors_unavailable, Call()).Times(1);
    firmware_update_with_availability->on_firmware_update_status_notification(-1, FirmwareStatusEnum::Downloaded);
}

// L01.FR.07: with AllowNewSessionsPendingFirmwareUpdate the connectors stay available until the last transaction ends,
// and the installation is released then although no availability change was scheduled
TEST_F(FirmwareUpdateConnectorAvailabilityTest, NewSessionsAllowedUntilLastTransactionEnds) {
    const auto& cv = ControllerComponentVariables::AllowNewSessionsPendingFirmwareUpdate;
    ASSERT_EQ(dm->set_value(cv.component, cv.variable.value(), AttributeEnum::Actual, "true", "test", true),
              SetVariableStatusEnum::Accepted);
    auto& evse = evse_manager->get_mock(1);
    start_transaction();

    EXPECT_CALL(evse, set_connector_operative_status(_, _, _)).Times(0);
    EXPECT_CALL(evse, set_evse_operative_status(_, _)).Times(0);
    EXPECT_CALL(all_connectors_unavailable, Call()).Times(0);
    firmware_update_with_availability->on_firmware_update_status_notification(1, FirmwareStatusEnum::SignatureVerified);
    // another transaction is still running
    firmware_update_with_availability->on_transaction_finished();
    testing::Mock::VerifyAndClearExpectations(&evse);
    testing::Mock::VerifyAndClearExpectations(&all_connectors_unavailable);

    ON_CALL(evse, get_connector_effective_operational_status(1))
        .WillByDefault(Return(OperationalStatusEnum::Inoperative));
    end_transaction();
    EXPECT_CALL(evse, set_connector_operative_status(1, OperationalStatusEnum::Inoperative, false)).Times(1);
    EXPECT_CALL(all_connectors_unavailable, Call()).Times(1);
    real_availability.handle_scheduled_change_availability_requests(1);
    firmware_update_with_availability->on_transaction_finished();
    // once per update
    firmware_update_with_availability->on_transaction_finished();
}

// An update that failed while it waited must not make the connectors unavailable any more
TEST_F(FirmwareUpdateConnectorAvailabilityTest, NewSessionsAllowedAndInstallationFailed) {
    const auto& cv = ControllerComponentVariables::AllowNewSessionsPendingFirmwareUpdate;
    ASSERT_EQ(dm->set_value(cv.component, cv.variable.value(), AttributeEnum::Actual, "true", "test", true),
              SetVariableStatusEnum::Accepted);
    auto& evse = evse_manager->get_mock(1);
    start_transaction();
    firmware_update_with_availability->on_firmware_update_status_notification(1, FirmwareStatusEnum::SignatureVerified);
    firmware_update_with_availability->on_firmware_update_status_notification(1,
                                                                              FirmwareStatusEnum::InstallationFailed);

    end_transaction();
    EXPECT_CALL(evse, set_connector_operative_status(_, OperationalStatusEnum::Inoperative, _)).Times(0);
    EXPECT_CALL(all_connectors_unavailable, Call()).Times(0);
    firmware_update_with_availability->on_transaction_finished();
}

TEST_F(FirmwareUpdateConnectorAvailabilityTest, InstallDisableQueuedFromUpdateCallbackIsKept) {
    start_transaction();
    update_callback = [this](const UpdateFirmwareRequest& request) {
        this->firmware_update_with_availability->on_firmware_update_status_notification(request.requestId,
                                                                                        FirmwareStatusEnum::Downloaded);
        UpdateFirmwareResponse response;
        response.status = UpdateFirmwareStatusEnum::Accepted;
        return response;
    };

    EXPECT_CALL(all_connectors_unavailable, Call()).Times(0);
    firmware_update_with_availability->handle_message(make_update_firmware_message(7));
    testing::Mock::VerifyAndClearExpectations(&all_connectors_unavailable);

    end_transaction();
    EXPECT_CALL(all_connectors_unavailable, Call()).Times(1);
    real_availability.handle_scheduled_change_availability_requests(1);
}

TEST_F(FirmwareUpdateConnectorAvailabilityTest, UpdateEndedInsideCallbackDoesNotArmNotification) {
    update_callback = [this](const UpdateFirmwareRequest& request) {
        this->firmware_update_with_availability->on_firmware_update_status_notification(
            request.requestId, FirmwareStatusEnum::DownloadFailed);
        UpdateFirmwareResponse response;
        response.status = UpdateFirmwareStatusEnum::Accepted;
        return response;
    };
    firmware_update_with_availability->handle_message(make_update_firmware_message(7));

    EXPECT_CALL(all_connectors_unavailable, Call()).Times(0);
    firmware_update_with_availability->on_all_connectors_unavailable();
}

} // namespace
