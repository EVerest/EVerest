// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <future>

#include <ocpp/v2/ctrlr_component_variables.hpp>
#include <ocpp/v2/device_model.hpp>
#include <ocpp/v2/functional_blocks/functional_block_context.hpp>

#define private public // Make everything in security.hpp public so we can trigger the timer.
#include <ocpp/v2/functional_blocks/security.hpp>
#undef private
#include <ocpp/v2/messages/CertificateSigned.hpp>
#include <ocpp/v2/messages/InstallCertificate.hpp>
#include <ocpp/v2/messages/Reset.hpp>
#include <ocpp/v2/messages/SecurityEventNotification.hpp>
#include <ocpp/v2/messages/SignCertificate.hpp>

#include "component_state_manager_mock.hpp"
#include "connectivity_manager_mock.hpp"
#include "device_model_test_helper.hpp"
#include "evse_manager_fake.hpp"
#include "evse_security_mock.hpp"
#include "message_dispatcher_mock.hpp"
#include "mocks/database_handler_mock.hpp"
#include "ocsp_updater_mock.hpp"
#include "timer_stub.hpp"

using namespace ocpp;
using namespace ocpp::v2;
using ::testing::_;
using ::testing::MockFunction;
using ::testing::Return;

namespace {
/// \brief Removes \p variable_names from the SecurityCtrlr component before the device model is handed to the fixture,
/// so a test can exercise the paths taken when an optional device model value is absent. set_value cannot express this:
/// validate_value rejects an empty value for an integer variable.
DeviceModel* device_model_without_security_ctrlr_variables(DeviceModelTestHelper& device_model_test_helper,
                                                           const std::vector<std::string>& variable_names) {
    for (const auto& variable_name : variable_names) {
        EXPECT_TRUE(device_model_test_helper.remove_variable_from_db("SecurityCtrlr", std::nullopt, std::nullopt,
                                                                     std::nullopt, variable_name, std::nullopt));
    }
    return device_model_test_helper.get_device_model();
}
} // namespace

class SecurityTest : public ::testing::Test {
public:
protected: // Members
    DeviceModelTestHelper device_model_test_helper;
    DeviceModel* device_model;
    MockMessageDispatcher mock_dispatcher;
    ocpp::MessageLogging logging;
    ocpp::EvseSecurityMock evse_security;
    ConnectivityManagerMock connectivity_manager;
    EvseManagerFake evse_manager;
    ComponentStateManagerMock component_state_manager;
    ::testing::NiceMock<ocpp::v2::DatabaseHandlerMock> database_handler_mock;
    OcspUpdaterMock ocsp_updater;
    MockFunction<void(const ocpp::CiString<50>& event_type, const std::optional<ocpp::CiString<255>>& tech_info)>
        security_event_callback_mock;
    std::atomic<ocpp::OcppProtocolVersion> ocpp_version;
    FunctionalBlockContext functional_block_context;
    std::function<bool(json)> send_callback{[](json) { return false; }};
    MessageQueue<MessageType> message_queue;
    Security security;

protected: // Functions
    SecurityTest() : SecurityTest(std::vector<std::string>{}) {
    }

    explicit SecurityTest(const std::vector<std::string>& removed_security_ctrlr_variables) :
        device_model_test_helper(),
        device_model(
            device_model_without_security_ctrlr_variables(device_model_test_helper, removed_security_ctrlr_variables)),
        logging(false, "", "", false, false, false, false, false, false, false, nullptr),
        evse_security(),
        connectivity_manager(),
        evse_manager(2),
        component_state_manager(),
        ocpp_version(ocpp::OcppProtocolVersion::v201),
        functional_block_context{
            this->mock_dispatcher,       *this->device_model, this->connectivity_manager,    this->evse_manager,
            this->database_handler_mock, this->evse_security, this->component_state_manager, this->ocpp_version},
        message_queue([this](json message) { return this->send_callback(message); }, MessageQueueConfig<MessageType>{},
                      nullptr),
        security(functional_block_context, message_queue, logging, ocsp_updater,
                 security_event_callback_mock.AsStdFunction()) {
    }

    ocpp::EnhancedMessage<MessageType> create_example_certificate_signed_request(
        const std::string& certificate_chain = "",
        const std::optional<ocpp::v2::CertificateSigningUseEnum> certificate_type = std::nullopt,
        const std::optional<std::int32_t> request_id = std::nullopt) {
        CertificateSignedRequest request;
        request.certificateChain = certificate_chain;
        request.certificateType = certificate_type;
        request.requestId = request_id;
        ocpp::Call<CertificateSignedRequest> call(request);
        ocpp::EnhancedMessage<MessageType> enhanced_message;
        enhanced_message.messageType = MessageType::CertificateSigned;
        enhanced_message.message = call;
        return enhanced_message;
    }

    ocpp::EnhancedMessage<MessageType>
    create_example_sign_certificate_response(const GenericStatusEnum status = GenericStatusEnum::Accepted) {
        SignCertificateResponse response;
        response.status = status;
        ocpp::CallResult<SignCertificateResponse> call_result;
        call_result.msg = response;
        ocpp::EnhancedMessage<MessageType> enhanced_message;
        enhanced_message.messageType = MessageType::SignCertificateResponse;
        enhanced_message.message = call_result;
        return enhanced_message;
    }

    void set_update_certificate_symlinks_enabled(DeviceModel* device_model, const bool enabled) {
        const auto& update_certificate_symlinks = ControllerComponentVariables::UpdateCertificateSymlinks;
        EXPECT_EQ(device_model->set_value(update_certificate_symlinks.component,
                                          update_certificate_symlinks.variable.value(), AttributeEnum::Actual,
                                          enabled ? "true" : "false", "default", true),
                  SetVariableStatusEnum::Accepted);
    }

    /// \brief Sets every device model value a ChargingStationCertificate CSR needs, so a test can reach the sending
    /// path without repeating the four set_value calls.
    void set_charging_station_csr_inputs() {
        this->device_model->set_value(ControllerComponentVariables::ChargeBoxSerialNumber.component,
                                      ControllerComponentVariables::ChargeBoxSerialNumber.variable.value(),
                                      AttributeEnum::Actual, "testserialnumber", "test", true);
        this->device_model->set_value(ControllerComponentVariables::OrganizationName.component,
                                      ControllerComponentVariables::OrganizationName.variable.value(),
                                      AttributeEnum::Actual, "testOrganization", "test", true);
        this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrCountryName.component,
                                      ControllerComponentVariables::ISO15118CtrlrCountryName.variable.value(),
                                      AttributeEnum::Actual, "testCountry", "test", true);
        this->device_model->set_value(ControllerComponentVariables::UseTPM.component,
                                      ControllerComponentVariables::UseTPM.variable.value(), AttributeEnum::Actual,
                                      "false", "test", true);
    }

    /// \brief Sets every device model value a SECC leaf (V2G / V2G20) CSR needs.
    void set_secc_csr_inputs() {
        this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrSeccId.component,
                                      ControllerComponentVariables::ISO15118CtrlrSeccId.variable.value(),
                                      AttributeEnum::Actual, "iso_testcommonname", "test", true);
        this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrOrganizationName.component,
                                      ControllerComponentVariables::ISO15118CtrlrOrganizationName.variable.value(),
                                      AttributeEnum::Actual, "iso_testOrganization", "test", true);
        this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrCountryName.component,
                                      ControllerComponentVariables::ISO15118CtrlrCountryName.variable.value(),
                                      AttributeEnum::Actual, "iso_testCountry", "test", true);
    }

    ocpp::EnhancedMessage<MessageType>
    create_example_install_certificate_request(const InstallCertificateUseEnum certificate_type) {
        InstallCertificateRequest request;
        request.certificateType = certificate_type;
        request.certificate = "";
        ocpp::Call<InstallCertificateRequest> call(request);
        ocpp::EnhancedMessage<MessageType> enhanced_message;
        enhanced_message.messageType = MessageType::InstallCertificate;
        enhanced_message.message = call;
        return enhanced_message;
    }

    void set_bool_variable(DeviceModel* device_model, const ComponentVariable& component_variable, const bool value) {
        EXPECT_EQ(device_model->set_value(component_variable.component, component_variable.variable.value(),
                                          AttributeEnum::Actual, value ? "true" : "false", "default", true),
                  SetVariableStatusEnum::Accepted);
    }

    void set_security_profile(DeviceModel* device_model, const int profile) {
        const auto& security_profile = ControllerComponentVariables::SecurityProfile;
        EXPECT_EQ(device_model->set_value(security_profile.component, security_profile.variable.value(),
                                          AttributeEnum::Actual, std::to_string(profile), "default", true),
                  SetVariableStatusEnum::Accepted);
    }
};

TEST_F(SecurityTest, handle_message_not_implemented) {
    // Try to handle a message with the wrong type, should throw an exception.
    ResetRequest request;
    request.type = ResetEnum::Immediate;
    ocpp::Call<ResetRequest> call(request);
    ocpp::EnhancedMessage<MessageType> enhanced_message;
    enhanced_message.messageType = MessageType::Reset;
    enhanced_message.message = call;

    EXPECT_THROW(security.handle_message(enhanced_message), MessageTypeNotImplementedException);
}

TEST_F(SecurityTest, handle_message_certificate_signed_v2gcertificate) {
    set_update_certificate_symlinks_enabled(this->device_model, true);

    // Leaf certificate should be updated.
    EXPECT_CALL(evse_security, update_leaf_certificate("", ocpp::CertificateSigningUseEnum::V2GCertificate))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));
    // For V2G certificates, OCSP cache update should be triggered.
    EXPECT_CALL(ocsp_updater, trigger_ocsp_cache_update()).Times(1);
    // For V2G certificates, a symlink update should be triggered when that is set in the device model
    EXPECT_CALL(evse_security, update_certificate_links(ocpp::CertificateSigningUseEnum::V2GCertificate)).Times(1);
    // As updating the leaf certificate is accepted, the call result will be 'Accepted'.
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).WillOnce([](const json& call_result) {
        auto response = call_result[ocpp::CALLRESULT_PAYLOAD].get<CertificateSignedResponse>();
        EXPECT_EQ(response.status, CertificateSignedStatusEnum::Accepted);
    });

    security.handle_message(
        create_example_certificate_signed_request("", ocpp::v2::CertificateSigningUseEnum::V2GCertificate));
}

TEST_F(SecurityTest, handle_message_certificate_signed_v2g20certificate) {
    set_update_certificate_symlinks_enabled(this->device_model, true);

    // The ISO 15118-20 leaf is installed as its own type ...
    EXPECT_CALL(evse_security, update_leaf_certificate("", ocpp::CertificateSigningUseEnum::V2G20Certificate))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));
    // ... shares the SECC OCSP cache with the -2 leaf ...
    EXPECT_CALL(ocsp_updater, trigger_ocsp_cache_update()).Times(1);
    // ... but the legacy -2 symlinks are never repointed at it, even with symlink updates enabled
    EXPECT_CALL(evse_security, update_certificate_links(_)).Times(0);
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).WillOnce([](const json& call_result) {
        auto response = call_result[ocpp::CALLRESULT_PAYLOAD].get<CertificateSignedResponse>();
        EXPECT_EQ(response.status, CertificateSignedStatusEnum::Accepted);
    });

    security.handle_message(
        create_example_certificate_signed_request("", ocpp::v2::CertificateSigningUseEnum::V2G20Certificate));
}

TEST_F(SecurityTest, handle_message_certificate_signed_v2gcertificate_symlinks_disabled) {
    set_update_certificate_symlinks_enabled(this->device_model, false);

    // Leaf certificate should be updated.
    EXPECT_CALL(evse_security, update_leaf_certificate("", ocpp::CertificateSigningUseEnum::V2GCertificate))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));
    // For V2G certificates, OCSP cache update should be triggered.
    EXPECT_CALL(ocsp_updater, trigger_ocsp_cache_update()).Times(1);
    // For V2G certificates, a symlink update should not be triggered when it is not set in the device model
    EXPECT_CALL(evse_security, update_certificate_links(ocpp::CertificateSigningUseEnum::V2GCertificate)).Times(0);
    // As updating the leaf certificate is accepted, the call result will be 'Accepted'.
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).WillOnce([](const json& call_result) {
        auto response = call_result[ocpp::CALLRESULT_PAYLOAD].get<CertificateSignedResponse>();
        EXPECT_EQ(response.status, CertificateSignedStatusEnum::Accepted);
    });

    security.handle_message(
        create_example_certificate_signed_request("", ocpp::v2::CertificateSigningUseEnum::V2GCertificate));
}

TEST_F(SecurityTest, handle_message_certificate_signed_v2gcertificate_update_leaf_not_accepted) {
    set_update_certificate_symlinks_enabled(this->device_model, true);

    // Leaf certificate should be updated, returns 'Expired'.
    EXPECT_CALL(evse_security, update_leaf_certificate("", ocpp::CertificateSigningUseEnum::V2GCertificate))
        .WillOnce(Return(ocpp::InstallCertificateResult::Expired));
    // For V2G certificates, OCSP cache update should be triggered, but only when updating leaf certificate is accepted.
    EXPECT_CALL(ocsp_updater, trigger_ocsp_cache_update()).Times(0);
    // For V2G certificates, a symlink update should be triggered when that is set in the device model
    EXPECT_CALL(evse_security, update_certificate_links(ocpp::CertificateSigningUseEnum::V2GCertificate)).Times(1);
    // As updating the leaf certificate is accepted, the call result will be 'Accepted'.
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).WillOnce([](const json& call_result) {
        auto response = call_result[ocpp::CALLRESULT_PAYLOAD].get<CertificateSignedResponse>();
        EXPECT_EQ(response.status, CertificateSignedStatusEnum::Rejected);
    });
    // Install certificate is not accepted, this should trigger a security event notification.
    EXPECT_CALL(security_event_callback_mock,
                Call(CiString<50>("InvalidChargingStationCertificate"),
                     std::optional<CiString<255>>(ocpp::conversions::install_certificate_result_to_string(
                         ocpp::InstallCertificateResult::Expired))));

    security.handle_message(
        create_example_certificate_signed_request("", ocpp::v2::CertificateSigningUseEnum::V2GCertificate));
}

TEST_F(SecurityTest, handle_message_certificate_signed_chargingstationcertificate_accepted_securityprofile_3) {
    set_update_certificate_symlinks_enabled(this->device_model, true);
    set_security_profile(this->device_model, 3);

    // Leaf certificate should be updated.
    EXPECT_CALL(evse_security, update_leaf_certificate("", ocpp::CertificateSigningUseEnum::ChargingStationCertificate))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));
    // For Charging Station certificates, OCSP cache update should NOT be triggered.
    EXPECT_CALL(ocsp_updater, trigger_ocsp_cache_update()).Times(0);
    // For V2G certificates, a symlink update should NOT be triggered, also not when it is set in the device model.
    EXPECT_CALL(evse_security, update_certificate_links(ocpp::CertificateSigningUseEnum::V2GCertificate)).Times(0);
    // As updating the leaf certificate is accepted, the call result will be 'Accepted'.
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).WillOnce([](const json& call_result) {
        auto response = call_result[ocpp::CALLRESULT_PAYLOAD].get<CertificateSignedResponse>();
        EXPECT_EQ(response.status, CertificateSignedStatusEnum::Accepted);
    });
    // The connectivity manager should be informed of the changed certificate (because of security profile 3)
    std::promise<void> certificate_changed;
    auto certificate_changed_future = certificate_changed.get_future();
    EXPECT_CALL(connectivity_manager, on_charging_station_certificate_changed()).WillOnce([&certificate_changed]() {
        certificate_changed.set_value();
    });
    // A security event notification should be sent (because of security profile 3)
    EXPECT_CALL(security_event_callback_mock,
                Call(CiString<50>("ReconfigurationOfSecurityParameters"),
                     std::optional<CiString<255>>("Changed charging station certificate")));

    message_queue.start();
    security.handle_message(
        create_example_certificate_signed_request("", ocpp::v2::CertificateSigningUseEnum::ChargingStationCertificate));
    EXPECT_EQ(certificate_changed_future.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    message_queue.stop();
}

TEST_F(SecurityTest,
       handle_message_certificate_signed_chargingstationcertificate_accepted_securityprofile_3_awaits_call_in_flight) {
    set_security_profile(this->device_model, 3);
    std::promise<void> call_sent;
    send_callback = [&call_sent](json) {
        call_sent.set_value();
        return true;
    };
    message_queue.start();
    message_queue.set_registration_status_accepted();
    message_queue.resume(std::chrono::seconds(0));
    message_queue.push_call(json{2, "in-flight", "Heartbeat", json::object()});
    EXPECT_EQ(call_sent.get_future().wait_for(std::chrono::seconds(1)), std::future_status::ready);

    EXPECT_CALL(evse_security, update_leaf_certificate("", ocpp::CertificateSigningUseEnum::ChargingStationCertificate))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_));
    EXPECT_CALL(security_event_callback_mock, Call(_, _));
    std::promise<void> certificate_changed;
    auto certificate_changed_future = certificate_changed.get_future();
    EXPECT_CALL(connectivity_manager, on_charging_station_certificate_changed()).WillOnce([&certificate_changed]() {
        certificate_changed.set_value();
    });

    security.handle_message(
        create_example_certificate_signed_request("", ocpp::v2::CertificateSigningUseEnum::ChargingStationCertificate));
    EXPECT_EQ(certificate_changed_future.wait_for(std::chrono::milliseconds(100)), std::future_status::timeout);

    message_queue.receive(json{3, "in-flight", {{"currentTime", DateTime().to_rfc3339()}}}.dump());
    EXPECT_EQ(certificate_changed_future.wait_for(std::chrono::seconds(1)), std::future_status::ready);

    message_queue.stop();
}

TEST_F(SecurityTest, handle_message_certificate_signed_chargingstationcertificate_accepted_securityprofile_1) {
    set_update_certificate_symlinks_enabled(this->device_model, true);
    set_security_profile(this->device_model, 1);

    // Leaf certificate should be updated.
    EXPECT_CALL(evse_security, update_leaf_certificate("", ocpp::CertificateSigningUseEnum::ChargingStationCertificate))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));
    // For Charging Station certificates, OCSP cache update should NOT be triggered.
    EXPECT_CALL(ocsp_updater, trigger_ocsp_cache_update()).Times(0);
    // For V2G certificates, a symlink update should NOT be triggered, also not when it is set in the device model.
    EXPECT_CALL(evse_security, update_certificate_links(ocpp::CertificateSigningUseEnum::V2GCertificate)).Times(0);
    // As updating the leaf certificate is accepted, the call result will be 'Accepted'.
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).WillOnce([](const json& call_result) {
        auto response = call_result[ocpp::CALLRESULT_PAYLOAD].get<CertificateSignedResponse>();
        EXPECT_EQ(response.status, CertificateSignedStatusEnum::Accepted);
    });
    // The connectivity manager should NOT be informed of the changed certificate (because of security profile < 3)
    EXPECT_CALL(connectivity_manager, on_charging_station_certificate_changed()).Times(0);
    // A security event notification should NOT be sent (because of security profile < 3)
    EXPECT_CALL(security_event_callback_mock, Call(_, _)).Times(0);

    // When no certificate type is given, charging station certificate type is used.
    security.handle_message(create_example_certificate_signed_request("", std::nullopt));
}

TEST_F(SecurityTest, handle_message_install_certificate_csms_root_not_allowed_on_unsecure_connection) {
    set_security_profile(this->device_model, 1);
    set_bool_variable(this->device_model, ControllerComponentVariables::AllowCSMSRootCertInstallWithUnsecureConnection,
                      false);

    // The certificate is never looked at.
    EXPECT_CALL(evse_security, install_ca_certificate(_, _)).Times(0);
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).WillOnce([](const json& call_result) {
        auto response = call_result[ocpp::CALLRESULT_PAYLOAD].get<InstallCertificateResponse>();
        EXPECT_EQ(response.status, InstallCertificateStatusEnum::Rejected);
        ASSERT_TRUE(response.statusInfo.has_value());
        EXPECT_EQ(response.statusInfo->reasonCode.get(), "Unspecified");
        ASSERT_TRUE(response.statusInfo->additionalInfo.has_value());
        EXPECT_EQ(response.statusInfo->additionalInfo->get(),
                  "CSMSRootCertificateInstallationNotAllowedWithUnsecureConnection");
    });

    security.handle_message(create_example_install_certificate_request(InstallCertificateUseEnum::CSMSRootCertificate));
}

TEST_F(SecurityTest, handle_message_install_certificate_manufacturer_root_not_allowed_on_unsecure_connection) {
    set_security_profile(this->device_model, 1);
    set_bool_variable(this->device_model, ControllerComponentVariables::AllowMFRootCertInstallWithUnsecureConnection,
                      false);

    EXPECT_CALL(evse_security, install_ca_certificate(_, _)).Times(0);
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).WillOnce([](const json& call_result) {
        auto response = call_result[ocpp::CALLRESULT_PAYLOAD].get<InstallCertificateResponse>();
        EXPECT_EQ(response.status, InstallCertificateStatusEnum::Rejected);
        ASSERT_TRUE(response.statusInfo.has_value());
        EXPECT_EQ(response.statusInfo->reasonCode.get(), "Unspecified");
        ASSERT_TRUE(response.statusInfo->additionalInfo.has_value());
        EXPECT_EQ(response.statusInfo->additionalInfo->get(),
                  "ManufacturerRootCertificateInstallationNotAllowedWithUnsecureConnection");
    });

    security.handle_message(
        create_example_install_certificate_request(InstallCertificateUseEnum::ManufacturerRootCertificate));
}

TEST_F(SecurityTest, handle_message_install_certificate_csms_root_allowed_on_unsecure_connection) {
    set_security_profile(this->device_model, 1);
    set_bool_variable(this->device_model, ControllerComponentVariables::AllowCSMSRootCertInstallWithUnsecureConnection,
                      true);

    EXPECT_CALL(evse_security, install_ca_certificate("", ocpp::CaCertificateType::CSMS))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).WillOnce([](const json& call_result) {
        auto response = call_result[ocpp::CALLRESULT_PAYLOAD].get<InstallCertificateResponse>();
        EXPECT_EQ(response.status, InstallCertificateStatusEnum::Accepted);
        EXPECT_FALSE(response.statusInfo.has_value());
    });
    EXPECT_CALL(security_event_callback_mock, Call(CiString<50>("ReconfigurationOfSecurityParameters"), _));

    security.handle_message(create_example_install_certificate_request(InstallCertificateUseEnum::CSMSRootCertificate));
}

TEST_F(SecurityTest, handle_message_install_certificate_oem_root_not_supported_unsecure_connection) {
    set_security_profile(this->device_model, 1);

    // Installing an OEM root certificate is not implemented, the refusal has nothing to do with the connection.
    EXPECT_CALL(evse_security, install_ca_certificate(_, _)).Times(0);
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).WillOnce([](const json& call_result) {
        auto response = call_result[ocpp::CALLRESULT_PAYLOAD].get<InstallCertificateResponse>();
        EXPECT_EQ(response.status, InstallCertificateStatusEnum::Rejected);
        ASSERT_TRUE(response.statusInfo.has_value());
        EXPECT_EQ(response.statusInfo->reasonCode.get(), "UnsupportedRequest");
        ASSERT_TRUE(response.statusInfo->additionalInfo.has_value());
        EXPECT_EQ(response.statusInfo->additionalInfo->get(), "OEMRootCertificateInstallationNotSupported");
    });

    security.handle_message(create_example_install_certificate_request(InstallCertificateUseEnum::OEMRootCertificate));
}

TEST_F(SecurityTest, handle_message_install_certificate_oem_root_not_supported_secure_connection) {
    set_security_profile(this->device_model, 3);

    // On a secure connection the request used to reach evse_security, where the conversion of the OEM certificate
    // type throws. It has to be rejected before that.
    EXPECT_CALL(evse_security, install_ca_certificate(_, _)).Times(0);
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).WillOnce([](const json& call_result) {
        auto response = call_result[ocpp::CALLRESULT_PAYLOAD].get<InstallCertificateResponse>();
        EXPECT_EQ(response.status, InstallCertificateStatusEnum::Rejected);
        ASSERT_TRUE(response.statusInfo.has_value());
        EXPECT_EQ(response.statusInfo->reasonCode.get(), "UnsupportedRequest");
    });

    security.handle_message(create_example_install_certificate_request(InstallCertificateUseEnum::OEMRootCertificate));
}

TEST_F(SecurityTest, sign_certificate_request_accepted) {
    this->device_model->set_value(ControllerComponentVariables::ChargeBoxSerialNumber.component,
                                  ControllerComponentVariables::ChargeBoxSerialNumber.variable.value(),
                                  AttributeEnum::Actual, "testserialnumber", "test", true);
    this->device_model->set_value(ControllerComponentVariables::OrganizationName.component,
                                  ControllerComponentVariables::OrganizationName.variable.value(),
                                  AttributeEnum::Actual, "testOrganization", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrCountryName.component,
                                  ControllerComponentVariables::ISO15118CtrlrCountryName.variable.value(),
                                  AttributeEnum::Actual, "testCountry", "test", true);
    this->device_model->set_value(ControllerComponentVariables::UseTPM.component,
                                  ControllerComponentVariables::UseTPM.variable.value(), AttributeEnum::Actual, "false",
                                  "test", true);

    // Let the request be accepted, with a CSR  in the result.
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";

    EXPECT_CALL(this->evse_security,
                generate_certificate_signing_request(ocpp::CertificateSigningUseEnum::ChargingStationCertificate,
                                                     "testCountry", "testOrganization", "testserialnumber", false))
        .WillOnce(Return(sign_request_result));

    // This will send a 'sign certificate request' to the CSMS.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([](const json& call, bool triggered) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        ASSERT_TRUE(request.certificateType.has_value());
        EXPECT_EQ(request.certificateType.value(), ocpp::v2::CertificateSigningUseEnum::ChargingStationCertificate);
        EXPECT_EQ(request.csr, "csr");
        EXPECT_FALSE(triggered);
    });

    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate, false);
}

TEST_F(SecurityTest, sign_certificate_request_falls_back_to_charge_point_serial_number) {
    ASSERT_TRUE(device_model_test_helper.set_variable_attribute_value_null(
        ControllerComponentVariables::ChargeBoxSerialNumber.component.name.get(), std::nullopt, std::nullopt,
        std::nullopt, ControllerComponentVariables::ChargeBoxSerialNumber.variable->name.get(), std::nullopt,
        AttributeEnum::Actual));
    device_model = device_model_test_helper.get_device_model();

    const FunctionalBlockContext b{
        this->mock_dispatcher,       *this->device_model, this->connectivity_manager,    this->evse_manager,
        this->database_handler_mock, this->evse_security, this->component_state_manager, this->ocpp_version};
    Security s(b, message_queue, logging, ocsp_updater, security_event_callback_mock.AsStdFunction());

    this->device_model->set_value(ControllerComponentVariables::ChargePointSerialNumber.component,
                                  ControllerComponentVariables::ChargePointSerialNumber.variable.value(),
                                  AttributeEnum::Actual, "cpserial", "test", true);
    this->device_model->set_value(ControllerComponentVariables::OrganizationName.component,
                                  ControllerComponentVariables::OrganizationName.variable.value(),
                                  AttributeEnum::Actual, "testOrganization", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrCountryName.component,
                                  ControllerComponentVariables::ISO15118CtrlrCountryName.variable.value(),
                                  AttributeEnum::Actual, "testCountry", "test", true);
    this->device_model->set_value(ControllerComponentVariables::UseTPM.component,
                                  ControllerComponentVariables::UseTPM.variable.value(), AttributeEnum::Actual, "false",
                                  "test", true);

    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";

    EXPECT_CALL(this->evse_security,
                generate_certificate_signing_request(ocpp::CertificateSigningUseEnum::ChargingStationCertificate,
                                                     "testCountry", "testOrganization", "cpserial", false))
        .WillOnce(Return(sign_request_result));
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _));

    s.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate, false);
}

TEST_F(SecurityTest, sign_certificate_request_twice) {
    // When a sign certificate request is done twice and the first does not have a response yet, the second request is
    // not handled.
    this->device_model->set_value(ControllerComponentVariables::ChargeBoxSerialNumber.component,
                                  ControllerComponentVariables::ChargeBoxSerialNumber.variable.value(),
                                  AttributeEnum::Actual, "testserialnumber", "test", true);
    this->device_model->set_value(ControllerComponentVariables::OrganizationName.component,
                                  ControllerComponentVariables::OrganizationName.variable.value(),
                                  AttributeEnum::Actual, "testOrganization", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrCountryName.component,
                                  ControllerComponentVariables::ISO15118CtrlrCountryName.variable.value(),
                                  AttributeEnum::Actual, "testCountry", "test", true);
    this->device_model->set_value(ControllerComponentVariables::UseTPM.component,
                                  ControllerComponentVariables::UseTPM.variable.value(), AttributeEnum::Actual, "false",
                                  "test", true);

    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";

    EXPECT_CALL(this->evse_security,
                generate_certificate_signing_request(ocpp::CertificateSigningUseEnum::ChargingStationCertificate,
                                                     "testCountry", "testOrganization", "testserialnumber", false))
        .WillOnce(Return(sign_request_result));

    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([](const json& call, bool triggered) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        ASSERT_TRUE(request.certificateType.has_value());
        EXPECT_EQ(request.certificateType.value(), ocpp::v2::CertificateSigningUseEnum::ChargingStationCertificate);
        EXPECT_EQ(request.csr, "csr");
        EXPECT_FALSE(triggered);
    });

    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate, false);

    // Now try a second time, which should fail because there is no answer yet.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).Times(0);

    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate, false);
}

TEST_F(SecurityTest, sign_certificate_request_triggered_dropped_while_awaiting) {
    // A TriggerMessage must not supersede an in-flight request. handle_trigger_message rejects the trigger while a
    // CertificateSigned.req is awaited, and the send path has to agree with that answer: no new request, and the
    // attempt chain of the in-flight request left alone. Triggered mirror of sign_certificate_request_twice.
    set_charging_station_csr_inputs();

    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";

    EXPECT_CALL(this->evse_security,
                generate_certificate_signing_request(ocpp::CertificateSigningUseEnum::ChargingStationCertificate,
                                                     "testCountry", "testOrganization", "testserialnumber", false))
        .Times(1)
        .WillOnce(Return(sign_request_result));

    // Only the initial, non-triggered request reaches the CSMS.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).Times(1);

    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate, false);
    ASSERT_TRUE(security.awaiting_certificate_signed);

    // A retry chain is already in progress; the dropped trigger must not restart it.
    security.csr_attempt = 4;

    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate, true);

    EXPECT_TRUE(security.awaiting_certificate_signed);
    EXPECT_EQ(security.csr_attempt, 4);
}

TEST_F(SecurityTest, is_sign_certificate_possible_absent_with_complete_configuration) {
    this->device_model->set_value(ControllerComponentVariables::ChargeBoxSerialNumber.component,
                                  ControllerComponentVariables::ChargeBoxSerialNumber.variable.value(),
                                  AttributeEnum::Actual, "testserialnumber", "test", true);
    this->device_model->set_value(ControllerComponentVariables::OrganizationName.component,
                                  ControllerComponentVariables::OrganizationName.variable.value(),
                                  AttributeEnum::Actual, "testOrganization", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrCountryName.component,
                                  ControllerComponentVariables::ISO15118CtrlrCountryName.variable.value(),
                                  AttributeEnum::Actual, "testCountry", "test", true);

    EXPECT_FALSE(
        security.is_sign_certificate_possible(ocpp::CertificateSigningUseEnum::ChargingStationCertificate).has_value());
}

TEST_F(SecurityTest, is_sign_certificate_possible_without_country) {
    // Mirrors sign_certificate_request_no_country, but asserts the gate the TriggerMessage handler consults rather
    // than the silent return.
    this->device_model->set_value(ControllerComponentVariables::ChargeBoxSerialNumber.component,
                                  ControllerComponentVariables::ChargeBoxSerialNumber.variable.value(),
                                  AttributeEnum::Actual, "testserialnumber", "test", true);
    this->device_model->set_value(ControllerComponentVariables::OrganizationName.component,
                                  ControllerComponentVariables::OrganizationName.variable.value(),
                                  AttributeEnum::Actual, "testOrganization", "test", true);

    const auto rejection =
        security.is_sign_certificate_possible(ocpp::CertificateSigningUseEnum::ChargingStationCertificate);
    ASSERT_TRUE(rejection.has_value());
    EXPECT_EQ(rejection->reasonCode.get(), "MissingDevModelInfo");
    // The CSMS is told which input is missing, not just that something is.
    ASSERT_TRUE(rejection->additionalInfo.has_value());
    EXPECT_EQ(rejection->additionalInfo->get(), "Missing country");
}

TEST_F(SecurityTest, is_sign_certificate_possible_lists_every_missing_input) {
    // None of the ISO15118Ctrlr inputs a V2G CSR needs are configured. Reporting only the first missing one would send
    // the operator round the loop once per input, so all of them are listed at once.
    const auto rejection = security.is_sign_certificate_possible(ocpp::CertificateSigningUseEnum::V2GCertificate);
    ASSERT_TRUE(rejection.has_value());
    ASSERT_TRUE(rejection->additionalInfo.has_value());
    EXPECT_EQ(rejection->additionalInfo->get(), "Missing commonName, country, organizationName");
}

TEST_F(SecurityTest, is_sign_certificate_possible_while_awaiting) {
    // The configuration is complete, so the only thing standing in the way is the awaited CertificateSigned.req. The
    // send path would drop a request in that state, so the gate the TriggerMessage handler consults has to report it
    // and let the handler reject instead of accepting and then staying silent.
    set_charging_station_csr_inputs();

    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillOnce(Return(sign_request_result));
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).Times(1);

    ASSERT_FALSE(
        security.is_sign_certificate_possible(ocpp::CertificateSigningUseEnum::ChargingStationCertificate).has_value());

    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate, false);
    ASSERT_TRUE(security.awaiting_certificate_signed);

    const auto rejection =
        security.is_sign_certificate_possible(ocpp::CertificateSigningUseEnum::ChargingStationCertificate);
    ASSERT_TRUE(rejection.has_value());
    EXPECT_EQ(rejection->reasonCode.get(), "Unspecified");
}

TEST_F(SecurityTest, sign_certificate_request_accepted_no_csr) {
    // Try to sign a certificate request, but the 'evse security' does not return a CSR.
    this->device_model->set_value(ControllerComponentVariables::ChargeBoxSerialNumber.component,
                                  ControllerComponentVariables::ChargeBoxSerialNumber.variable.value(),
                                  AttributeEnum::Actual, "testserialnumber", "test", true);
    this->device_model->set_value(ControllerComponentVariables::OrganizationName.component,
                                  ControllerComponentVariables::OrganizationName.variable.value(),
                                  AttributeEnum::Actual, "testOrganization", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrCountryName.component,
                                  ControllerComponentVariables::ISO15118CtrlrCountryName.variable.value(),
                                  AttributeEnum::Actual, "testCountry", "test", true);
    this->device_model->set_value(ControllerComponentVariables::UseTPM.component,
                                  ControllerComponentVariables::UseTPM.variable.value(), AttributeEnum::Actual, "false",
                                  "test", true);

    // An empty CSR is returned, although the status is 'Accepted'.
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = std::nullopt;

    EXPECT_CALL(this->evse_security,
                generate_certificate_signing_request(ocpp::CertificateSigningUseEnum::ChargingStationCertificate,
                                                     "testCountry", "testOrganization", "testserialnumber", false))
        .WillOnce(Return(sign_request_result));

    // A security event notification will be sent to inform the CSMS that the generation of the CSR has failed.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([](const json& call, bool triggered) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SecurityEventNotificationRequest>();
        EXPECT_EQ(request.get_type(), "SecurityEventNotification");
        EXPECT_EQ(request.type.get(), ocpp::security_events::CSRGENERATIONFAILED);
        EXPECT_FALSE(triggered);
    });

    // And a security event is sent as well.
    EXPECT_CALL(security_event_callback_mock, Call(CiString<50>(ocpp::security_events::CSRGENERATIONFAILED), _));

    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate, false);
}

TEST_F(SecurityTest, sign_certificate_request_not_accepted) {
    this->device_model->set_value(ControllerComponentVariables::ChargeBoxSerialNumber.component,
                                  ControllerComponentVariables::ChargeBoxSerialNumber.variable.value(),
                                  AttributeEnum::Actual, "testserialnumber", "test", true);
    this->device_model->set_value(ControllerComponentVariables::OrganizationName.component,
                                  ControllerComponentVariables::OrganizationName.variable.value(),
                                  AttributeEnum::Actual, "testOrganization", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrCountryName.component,
                                  ControllerComponentVariables::ISO15118CtrlrCountryName.variable.value(),
                                  AttributeEnum::Actual, "testCountry", "test", true);
    this->device_model->set_value(ControllerComponentVariables::UseTPM.component,
                                  ControllerComponentVariables::UseTPM.variable.value(), AttributeEnum::Actual, "false",
                                  "test", true);

    // Try to send a certificate request, but the generation of the CSR fails.
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::GenerationError;
    sign_request_result.csr = "csr";

    EXPECT_CALL(this->evse_security,
                generate_certificate_signing_request(ocpp::CertificateSigningUseEnum::ChargingStationCertificate,
                                                     "testCountry", "testOrganization", "testserialnumber", false))
        .WillOnce(Return(sign_request_result));

    // A security event notification is sent to the CSMS to let it know that the CSR generation has failed.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([](const json& call, bool triggered) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SecurityEventNotificationRequest>();
        EXPECT_EQ(request.get_type(), "SecurityEventNotification");
        EXPECT_EQ(request.type.get(), ocpp::security_events::CSRGENERATIONFAILED);
        EXPECT_FALSE(triggered);
    });

    // And a security event is sent.
    EXPECT_CALL(security_event_callback_mock, Call(CiString<50>(ocpp::security_events::CSRGENERATIONFAILED), _));

    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate, false);
}

TEST_F(SecurityTest, sign_certificate_request_no_organization_name) {
    // Try to sign certificate request, but the organization name is not given.
    device_model_test_helper.remove_variable_from_db(
        ControllerComponentVariables::OrganizationName.component.name.get(), std::nullopt, std::nullopt, std::nullopt,
        ControllerComponentVariables::OrganizationName.variable->name.get(), std::nullopt);

    device_model = device_model_test_helper.get_device_model();
    const FunctionalBlockContext b{
        this->mock_dispatcher,       *this->device_model, this->connectivity_manager,    this->evse_manager,
        this->database_handler_mock, this->evse_security, this->component_state_manager, this->ocpp_version};
    Security s(b, message_queue, logging, ocsp_updater, security_event_callback_mock.AsStdFunction());

    this->device_model->set_value(ControllerComponentVariables::ChargeBoxSerialNumber.component,
                                  ControllerComponentVariables::ChargeBoxSerialNumber.variable.value(),
                                  AttributeEnum::Actual, "testserialnumber", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrCountryName.component,
                                  ControllerComponentVariables::ISO15118CtrlrCountryName.variable.value(),
                                  AttributeEnum::Actual, "testCountry", "test", true);
    this->device_model->set_value(ControllerComponentVariables::UseTPM.component,
                                  ControllerComponentVariables::UseTPM.variable.value(), AttributeEnum::Actual, "false",
                                  "test", true);

    // So the request will not be sent at all.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).Times(0);

    s.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate, false);
}

TEST_F(SecurityTest, sign_certificate_request_no_serial_number) {
    // Try to sign certificate request, but the serial number is not given.
    device_model_test_helper.remove_variable_from_db(
        ControllerComponentVariables::OrganizationName.component.name.get(), std::nullopt, std::nullopt, std::nullopt,
        ControllerComponentVariables::OrganizationName.variable->name.get(), std::nullopt);

    device_model = device_model_test_helper.get_device_model();

    const FunctionalBlockContext b{
        this->mock_dispatcher,       *this->device_model, this->connectivity_manager,    this->evse_manager,
        this->database_handler_mock, this->evse_security, this->component_state_manager, this->ocpp_version};
    Security s(b, message_queue, logging, ocsp_updater, security_event_callback_mock.AsStdFunction());

    this->device_model->set_value(ControllerComponentVariables::OrganizationName.component,
                                  ControllerComponentVariables::OrganizationName.variable.value(),
                                  AttributeEnum::Actual, "testOrganization", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrCountryName.component,
                                  ControllerComponentVariables::ISO15118CtrlrCountryName.variable.value(),
                                  AttributeEnum::Actual, "testCountry", "test", true);
    this->device_model->set_value(ControllerComponentVariables::UseTPM.component,
                                  ControllerComponentVariables::UseTPM.variable.value(), AttributeEnum::Actual, "false",
                                  "test", true);

    // So the request will not be sent at all.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).Times(0);

    s.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate, false);
}

TEST_F(SecurityTest, sign_certificate_request_no_country) {
    // Try to sign certificate request, but the country is not given.
    device_model_test_helper.remove_variable_from_db(
        ControllerComponentVariables::OrganizationName.component.name.get(), std::nullopt, std::nullopt, std::nullopt,
        ControllerComponentVariables::OrganizationName.variable->name.get(), std::nullopt);

    device_model = device_model_test_helper.get_device_model();
    const FunctionalBlockContext b{
        this->mock_dispatcher,       *this->device_model, this->connectivity_manager,    this->evse_manager,
        this->database_handler_mock, this->evse_security, this->component_state_manager, this->ocpp_version};
    Security s(b, message_queue, logging, ocsp_updater, security_event_callback_mock.AsStdFunction());

    this->device_model->set_value(ControllerComponentVariables::OrganizationName.component,
                                  ControllerComponentVariables::OrganizationName.variable.value(),
                                  AttributeEnum::Actual, "testOrganization", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ChargeBoxSerialNumber.component,
                                  ControllerComponentVariables::ChargeBoxSerialNumber.variable.value(),
                                  AttributeEnum::Actual, "testserialnumber", "test", true);
    this->device_model->set_value(ControllerComponentVariables::UseTPM.component,
                                  ControllerComponentVariables::UseTPM.variable.value(), AttributeEnum::Actual, "false",
                                  "test", true);

    // So the request will not be sent at all.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).Times(0);

    s.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate, false);
}

TEST_F(SecurityTest, sign_certificate_request_v2g_accepted) {
    // Try to sign v2g certificate request.
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrSeccId.component,
                                  ControllerComponentVariables::ISO15118CtrlrSeccId.variable.value(),
                                  AttributeEnum::Actual, "iso_testcommonname", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrOrganizationName.component,
                                  ControllerComponentVariables::ISO15118CtrlrOrganizationName.variable.value(),
                                  AttributeEnum::Actual, "iso_testOrganization", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrCountryName.component,
                                  ControllerComponentVariables::ISO15118CtrlrCountryName.variable.value(),
                                  AttributeEnum::Actual, "iso_testCountry", "test", true);
    this->device_model->set_value(ControllerComponentVariables::UseTPMSeccLeafCertificate.component,
                                  ControllerComponentVariables::UseTPMSeccLeafCertificate.variable.value(),
                                  AttributeEnum::Actual, "true", "test", true);

    // Which is accepted by 'evse security'.
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";

    EXPECT_CALL(this->evse_security,
                generate_certificate_signing_request(ocpp::CertificateSigningUseEnum::V2GCertificate, "iso_testCountry",
                                                     "iso_testOrganization", "iso_testcommonname", true))
        .WillOnce(Return(sign_request_result));

    // This will send a 'SignCertificateRequest' to the CSMS.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([](const json& call, bool triggered) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        ASSERT_TRUE(request.certificateType.has_value());
        EXPECT_EQ(request.certificateType.value(), ocpp::v2::CertificateSigningUseEnum::V2GCertificate);
        EXPECT_EQ(request.csr, "csr");
        EXPECT_TRUE(triggered);
    });

    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2GCertificate, true);
}

TEST_F(SecurityTest, sign_certificate_request_v2g20_accepted) {
    // The ISO 15118-20 SECC leaf uses the same ISO15118Ctrlr CSR inputs and TPM setting as the -2 leaf, but is
    // requested with the OCPP 2.1 certificateType V2G20Certificate.
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrSeccId.component,
                                  ControllerComponentVariables::ISO15118CtrlrSeccId.variable.value(),
                                  AttributeEnum::Actual, "iso_testcommonname", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrOrganizationName.component,
                                  ControllerComponentVariables::ISO15118CtrlrOrganizationName.variable.value(),
                                  AttributeEnum::Actual, "iso_testOrganization", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrCountryName.component,
                                  ControllerComponentVariables::ISO15118CtrlrCountryName.variable.value(),
                                  AttributeEnum::Actual, "iso_testCountry", "test", true);
    this->device_model->set_value(ControllerComponentVariables::UseTPMSeccLeafCertificate.component,
                                  ControllerComponentVariables::UseTPMSeccLeafCertificate.variable.value(),
                                  AttributeEnum::Actual, "true", "test", true);

    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr20";

    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(
                                         ocpp::CertificateSigningUseEnum::V2G20Certificate, "iso_testCountry",
                                         "iso_testOrganization", "iso_testcommonname", true))
        .WillOnce(Return(sign_request_result));

    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([](const json& call, bool triggered) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        ASSERT_TRUE(request.certificateType.has_value());
        EXPECT_EQ(request.certificateType.value(), ocpp::v2::CertificateSigningUseEnum::V2G20Certificate);
        EXPECT_EQ(request.csr, "csr20");
        EXPECT_FALSE(triggered);
    });

    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2G20Certificate);
}

TEST_F(SecurityTest, sign_certificate_request_carries_request_id_on_ocpp21_only) {
    // A02.FR.24: on OCPP 2.1 every SignCertificate.req carries a fresh requestId; the 2.0.1 schema lacks the field.
    set_charging_station_csr_inputs();
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillRepeatedly(Return(sign_request_result));

    this->ocpp_version = ocpp::OcppProtocolVersion::v201;
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([](const json& call, bool) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        EXPECT_FALSE(request.requestId.has_value());
    });
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate);
    // the CSMS answers without requestId, as a 2.0.1 CSMS does
    EXPECT_CALL(evse_security, update_leaf_certificate(_, _))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).Times(1);
    security.handle_message(create_example_certificate_signed_request(
        "", ocpp::v2::CertificateSigningUseEnum::ChargingStationCertificate, std::nullopt));

    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    std::vector<std::int32_t> request_ids;
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).Times(2).WillRepeatedly([&](const json& call, bool) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        ASSERT_TRUE(request.requestId.has_value());
        request_ids.push_back(request.requestId.value());
    });
    EXPECT_CALL(evse_security, update_leaf_certificate(_, _))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).Times(1);
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate);
    ASSERT_EQ(request_ids.size(), 1);
    // answering with the matching requestId completes the exchange ...
    security.handle_message(create_example_certificate_signed_request(
        "", ocpp::v2::CertificateSigningUseEnum::ChargingStationCertificate, request_ids.at(0)));
    // ... and the next request gets a different requestId
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate);
    ASSERT_EQ(request_ids.size(), 2);
    EXPECT_NE(request_ids.at(0), request_ids.at(1));
}

TEST_F(SecurityTest, certificate_signed_unknown_request_id_rejected_and_keeps_awaiting) {
    // A02.FR.26: a CertificateSigned.req with a requestId that does not belong to the outstanding
    // SignCertificate.req is rejected without installing anything, and the outstanding request stays outstanding.
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    set_secc_csr_inputs();
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillOnce(Return(sign_request_result));

    std::int32_t request_id = -1;
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([&](const json& call, bool) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        ASSERT_TRUE(request.requestId.has_value());
        request_id = request.requestId.value();
    });
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2G20Certificate);

    EXPECT_CALL(evse_security, update_leaf_certificate(_, _)).Times(0);
    EXPECT_CALL(ocsp_updater, trigger_ocsp_cache_update()).Times(0);
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).WillOnce([](const json& call_result) {
        auto response = call_result[ocpp::CALLRESULT_PAYLOAD].get<CertificateSignedResponse>();
        EXPECT_EQ(response.status, CertificateSignedStatusEnum::Rejected);
        ASSERT_TRUE(response.statusInfo.has_value());
        EXPECT_EQ(response.statusInfo->additionalInfo.value().get(), "Unknown requestId");
    });
    security.handle_message(create_example_certificate_signed_request(
        "", ocpp::v2::CertificateSigningUseEnum::V2G20Certificate, request_id + 1));

    // still awaiting: a new SignCertificate.req is refused ...
    EXPECT_TRUE(security.is_sign_certificate_possible(ocpp::CertificateSigningUseEnum::V2GCertificate).has_value());

    // ... and the matching answer is still installed
    EXPECT_CALL(evse_security, update_leaf_certificate("", ocpp::CertificateSigningUseEnum::V2G20Certificate))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));
    EXPECT_CALL(ocsp_updater, trigger_ocsp_cache_update()).Times(1);
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).WillOnce([](const json& call_result) {
        auto response = call_result[ocpp::CALLRESULT_PAYLOAD].get<CertificateSignedResponse>();
        EXPECT_EQ(response.status, CertificateSignedStatusEnum::Accepted);
    });
    security.handle_message(create_example_certificate_signed_request(
        "", ocpp::v2::CertificateSigningUseEnum::V2G20Certificate, request_id));
    EXPECT_FALSE(security.is_sign_certificate_possible(ocpp::CertificateSigningUseEnum::V2GCertificate).has_value());
}

TEST_F(SecurityTest, certificate_signed_with_request_id_while_nothing_outstanding_rejected) {
    // A02.FR.26 also applies when no SignCertificate.req is outstanding at all
    EXPECT_CALL(evse_security, update_leaf_certificate(_, _)).Times(0);
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).WillOnce([](const json& call_result) {
        auto response = call_result[ocpp::CALLRESULT_PAYLOAD].get<CertificateSignedResponse>();
        EXPECT_EQ(response.status, CertificateSignedStatusEnum::Rejected);
    });
    security.handle_message(
        create_example_certificate_signed_request("", ocpp::v2::CertificateSigningUseEnum::V2GCertificate, 42));
}

namespace {
ocpp::CertificateHashDataType make_hash(const std::string& name_hash, const std::string& key_hash,
                                        const std::string& serial) {
    ocpp::CertificateHashDataType hash;
    hash.hashAlgorithm = ocpp::HashAlgorithmEnumType::SHA256;
    hash.issuerNameHash = name_hash;
    hash.issuerKeyHash = key_hash;
    hash.serialNumber = serial;
    return hash;
}

ocpp::CertificateHashDataChain make_root(const ocpp::CertificateHashDataType& hash) {
    ocpp::CertificateHashDataChain root;
    root.certificateType = ocpp::CertificateType::V2GRootCertificate;
    root.certificateHashData = hash;
    return root;
}

ocpp::CertificateHashDataChain make_root(const ocpp::CertificateHashDataType& hash, const std::string& key_algorithm) {
    auto root = make_root(hash);
    root.publicKeyAlgorithm = key_algorithm;
    return root;
}

// A leaf whose chain is leaf -> sub-CA -> (root identified by root_name_hash / root_key_hash)
ocpp::GetCertificateInfoResult make_leaf_under(const std::string& root_name_hash, const std::string& root_key_hash) {
    ocpp::GetCertificateInfoResult result;
    result.status = ocpp::GetCertificateInfoStatus::Accepted;
    ocpp::CertificateInfo info;
    info.certificate_count = 2;
    info.ocsp.push_back({make_hash("subca_name", "subca_key", "01"), std::nullopt});
    info.ocsp.push_back({make_hash(root_name_hash, root_key_hash, "02"), std::nullopt});
    result.info = info;
    return result;
}

// self-signed: the root's hash data names its own subject and key
const auto root_a = make_hash("root_a_name", "root_a_key", "0a");
const auto root_b = make_hash("root_b_name", "root_b_key", "0b");
} // namespace

TEST_F(SecurityTest, sign_certificate_request_v2g20_hash_root_certificate_from_installed_leaf) {
    // A02.FR.27: the SECC CSR names the root the current leaf chains to, even when several V2G roots are installed
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    set_secc_csr_inputs();
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr20";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillOnce(Return(sign_request_result));
    EXPECT_CALL(this->evse_security, get_installed_certificates(
                                         std::vector<ocpp::CertificateType>{ocpp::CertificateType::V2GRootCertificate}))
        .WillOnce(Return(std::vector<ocpp::CertificateHashDataChain>{make_root(root_a), make_root(root_b)}));
    EXPECT_CALL(this->evse_security, get_leaf_certificate_info(ocpp::CertificateSigningUseEnum::V2G20Certificate, true))
        .WillOnce(Return(make_leaf_under("root_b_name", "root_b_key")));

    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([](const json& call, bool) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        ASSERT_TRUE(request.hashRootCertificate.has_value());
        EXPECT_EQ(request.hashRootCertificate->issuerNameHash.get(), "root_b_name");
        EXPECT_EQ(request.hashRootCertificate->issuerKeyHash.get(), "root_b_key");
        EXPECT_EQ(request.hashRootCertificate->serialNumber.get(), "0b");
    });
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2G20Certificate);
}

TEST_F(SecurityTest, sign_certificate_request_v2g_hash_root_certificate_single_root_without_leaf) {
    // initial provisioning: no leaf yet, one V2G root installed -> that root is named
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    set_secc_csr_inputs();
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillOnce(Return(sign_request_result));
    EXPECT_CALL(this->evse_security, get_installed_certificates(_))
        .WillOnce(Return(std::vector<ocpp::CertificateHashDataChain>{make_root(root_a)}));
    EXPECT_CALL(this->evse_security, get_leaf_certificate_info(ocpp::CertificateSigningUseEnum::V2GCertificate, true))
        .WillOnce(Return(ocpp::GetCertificateInfoResult{}));

    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([](const json& call, bool) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        ASSERT_TRUE(request.hashRootCertificate.has_value());
        EXPECT_EQ(request.hashRootCertificate->serialNumber.get(), "0a");
    });
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2GCertificate);
}

TEST_F(SecurityTest, sign_certificate_request_no_hash_root_certificate_when_ambiguous_or_ocpp201) {
    set_secc_csr_inputs();
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillRepeatedly(Return(sign_request_result));
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).Times(2).WillRepeatedly([](const json& call, bool) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        EXPECT_FALSE(request.hashRootCertificate.has_value());
    });

    // two roots, no leaf -> the PKI choice is left to the CSMS
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    EXPECT_CALL(this->evse_security, get_installed_certificates(_))
        .WillOnce(Return(std::vector<ocpp::CertificateHashDataChain>{make_root(root_a), make_root(root_b)}));
    EXPECT_CALL(this->evse_security, get_leaf_certificate_info(_, true))
        .WillOnce(Return(ocpp::GetCertificateInfoResult{}));
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2GCertificate);
    EXPECT_CALL(evse_security, update_leaf_certificate(_, _))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).Times(1);
    security.handle_message(
        create_example_certificate_signed_request("", ocpp::v2::CertificateSigningUseEnum::V2GCertificate));

    // OCPP 2.0.1 has no hashRootCertificate field, so the roots are not even queried
    this->ocpp_version = ocpp::OcppProtocolVersion::v201;
    EXPECT_CALL(this->evse_security, get_installed_certificates(_)).Times(0);
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2GCertificate);
}

TEST_F(SecurityTest, sign_certificate_request_v2g20_hash_root_certificate_is_the_secp521r1_root) {
    // initial -20 provisioning: only a secp521r1 (or Ed448) root can issue the -20 leaf, so it is named although
    // a prime256v1 root is installed as well
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    set_secc_csr_inputs();
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr20";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillOnce(Return(sign_request_result));
    EXPECT_CALL(this->evse_security, get_installed_certificates(_))
        .WillOnce(Return(std::vector<ocpp::CertificateHashDataChain>{make_root(root_a, "prime256v1"),
                                                                     make_root(root_b, "secp521r1")}));
    EXPECT_CALL(this->evse_security, get_leaf_certificate_info(ocpp::CertificateSigningUseEnum::V2G20Certificate, true))
        .WillOnce(Return(ocpp::GetCertificateInfoResult{}));

    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([](const json& call, bool) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        ASSERT_TRUE(request.hashRootCertificate.has_value());
        EXPECT_EQ(request.hashRootCertificate->serialNumber.get(), "0b");
    });
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2G20Certificate);
}

TEST_F(SecurityTest, sign_certificate_request_v2g20_hash_root_certificate_skips_a_prime256v1_issuer) {
    // a -20 leaf wrongly issued under the -2 hierarchy does not make its prime256v1 root the renewal target
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    set_secc_csr_inputs();
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr20";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillOnce(Return(sign_request_result));
    EXPECT_CALL(this->evse_security, get_installed_certificates(_))
        .WillOnce(Return(std::vector<ocpp::CertificateHashDataChain>{make_root(root_a, "prime256v1"),
                                                                     make_root(root_b, "secp521r1")}));
    EXPECT_CALL(this->evse_security, get_leaf_certificate_info(ocpp::CertificateSigningUseEnum::V2G20Certificate, true))
        .WillOnce(Return(make_leaf_under("root_a_name", "root_a_key")));

    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([](const json& call, bool) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        ASSERT_TRUE(request.hashRootCertificate.has_value());
        EXPECT_EQ(request.hashRootCertificate->serialNumber.get(), "0b");
    });
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2G20Certificate);
}

TEST_F(SecurityTest, sign_certificate_request_v2g_hash_root_certificate_excludes_secp521r1_roots) {
    // the -2 leaf: the secp521r1 root is not a candidate, one prime256v1 root is named, two are ambiguous
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    set_secc_csr_inputs();
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillRepeatedly(Return(sign_request_result));
    EXPECT_CALL(this->evse_security, get_leaf_certificate_info(ocpp::CertificateSigningUseEnum::V2GCertificate, true))
        .WillRepeatedly(Return(ocpp::GetCertificateInfoResult{}));

    EXPECT_CALL(this->evse_security, get_installed_certificates(_))
        .WillOnce(Return(std::vector<ocpp::CertificateHashDataChain>{make_root(root_a, "prime256v1"),
                                                                     make_root(root_b, "secp521r1")}));
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([](const json& call, bool) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        ASSERT_TRUE(request.hashRootCertificate.has_value());
        EXPECT_EQ(request.hashRootCertificate->serialNumber.get(), "0a");
    });
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2GCertificate);
    EXPECT_CALL(evse_security, update_leaf_certificate(_, _))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).Times(1);
    security.handle_message(
        create_example_certificate_signed_request("", ocpp::v2::CertificateSigningUseEnum::V2GCertificate));

    const auto root_c = make_hash("root_c_name", "root_c_key", "0c");
    EXPECT_CALL(this->evse_security, get_installed_certificates(_))
        .WillOnce(Return(std::vector<ocpp::CertificateHashDataChain>{
            make_root(root_a, "prime256v1"), make_root(root_b, "secp521r1"), make_root(root_c, "prime256v1")}));
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([](const json& call, bool) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        EXPECT_FALSE(request.hashRootCertificate.has_value());
    });
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2GCertificate);
}

TEST_F(SecurityTest, certificate_signed_without_type_installs_as_awaited_secc_leaf) {
    // The CSMS is only recommended to echo certificateType (A02.FR.14). Without it, the chain answers the
    // outstanding SignCertificate.req instead of being mistaken for the CSMS client certificate.
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    set_secc_csr_inputs();
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr20";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillOnce(Return(sign_request_result));
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).Times(1);
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2G20Certificate);

    EXPECT_CALL(evse_security, update_leaf_certificate("", ocpp::CertificateSigningUseEnum::V2G20Certificate))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));
    EXPECT_CALL(ocsp_updater, trigger_ocsp_cache_update()).Times(1);
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).WillOnce([](const json& call_result) {
        auto response = call_result[ocpp::CALLRESULT_PAYLOAD].get<CertificateSignedResponse>();
        EXPECT_EQ(response.status, CertificateSignedStatusEnum::Accepted);
    });
    security.handle_message(create_example_certificate_signed_request("", std::nullopt));
}

TEST_F(SecurityTest, certificate_signed_without_type_and_nothing_awaited_is_charging_station_certificate) {
    EXPECT_CALL(evse_security, update_leaf_certificate("", ocpp::CertificateSigningUseEnum::ChargingStationCertificate))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).Times(1);
    security.handle_message(create_example_certificate_signed_request("", std::nullopt));
}

TEST_F(SecurityTest, certificate_signed_matching_request_id_with_contradicting_type_rejected_and_keeps_awaiting) {
    // the chain is installed under neither type, and the outstanding request can still be answered correctly
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    set_secc_csr_inputs();
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr20";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillOnce(Return(sign_request_result));
    std::int32_t request_id = -1;
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([&](const json& call, bool) {
        request_id = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>().requestId.value();
    });
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2G20Certificate);

    EXPECT_CALL(evse_security, update_leaf_certificate(_, _)).Times(0);
    EXPECT_CALL(ocsp_updater, trigger_ocsp_cache_update()).Times(0);
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).WillOnce([](const json& call_result) {
        auto response = call_result[ocpp::CALLRESULT_PAYLOAD].get<CertificateSignedResponse>();
        EXPECT_EQ(response.status, CertificateSignedStatusEnum::Rejected);
        ASSERT_TRUE(response.statusInfo.has_value());
        EXPECT_EQ(response.statusInfo->additionalInfo.value().get(), "certificateType does not match requestId");
    });
    security.handle_message(create_example_certificate_signed_request(
        "", ocpp::v2::CertificateSigningUseEnum::ChargingStationCertificate, request_id));
    EXPECT_TRUE(security.is_sign_certificate_possible(ocpp::CertificateSigningUseEnum::V2GCertificate).has_value());

    EXPECT_CALL(evse_security, update_leaf_certificate("", ocpp::CertificateSigningUseEnum::V2G20Certificate))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));
    EXPECT_CALL(ocsp_updater, trigger_ocsp_cache_update()).Times(1);
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).WillOnce([](const json& call_result) {
        auto response = call_result[ocpp::CALLRESULT_PAYLOAD].get<CertificateSignedResponse>();
        EXPECT_EQ(response.status, CertificateSignedStatusEnum::Accepted);
    });
    security.handle_message(create_example_certificate_signed_request(
        "", ocpp::v2::CertificateSigningUseEnum::V2G20Certificate, request_id));
}

TEST_F(SecurityTest, v2g20_certificate_installation_enabled_requires_v21_and_v2g_installation) {
    const auto set_bool = [this](const ComponentVariable& cv, const bool value) {
        this->device_model->set_value(cv.component, cv.variable.value(), AttributeEnum::Actual,
                                      value ? "true" : "false", "test", true);
    };
    set_bool(ControllerComponentVariables::V2GCertificateInstallationEnabled, true);

    // A 2.0.1 CSMS does not know V2G20Certificate
    this->ocpp_version = ocpp::OcppProtocolVersion::v201;
    EXPECT_FALSE(security.v2g20_certificate_installation_enabled());

    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    EXPECT_TRUE(security.v2g20_certificate_installation_enabled());

    // ISO15118Ctrlr.V2GCertificateInstallationEnabled governs both SECC leafs
    set_bool(ControllerComponentVariables::V2GCertificateInstallationEnabled, false);
    EXPECT_FALSE(security.v2g20_certificate_installation_enabled());
}

TEST_F(SecurityTest, secc_leaf_expiry_check_requests_the_second_leaf_once_the_first_is_signed) {
    // Only one SignCertificate.req can be outstanding, so when both SECC leafs are due the second one is requested
    // as soon as the CSMS has sent the first, not at the next expiry check
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    set_bool_variable(this->device_model, ControllerComponentVariables::V2GCertificateInstallationEnabled, true);
    set_secc_csr_inputs();
    EXPECT_CALL(this->evse_security, get_leaf_expiry_days_count(_)).WillRepeatedly(Return(0));
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillRepeatedly(Return(sign_request_result));
    std::vector<ocpp::v2::CertificateSigningUseEnum> requested;
    std::optional<std::int32_t> request_id;
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillRepeatedly([&](const json& call, bool) {
        const auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        requested.push_back(request.certificateType.value());
        request_id = request.requestId;
    });

    security.check_secc_certificates_expiration();
    EXPECT_THAT(requested, ::testing::ElementsAre(ocpp::v2::CertificateSigningUseEnum::V2GCertificate));

    EXPECT_CALL(evse_security, update_leaf_certificate("", ocpp::CertificateSigningUseEnum::V2GCertificate))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));
    EXPECT_CALL(ocsp_updater, trigger_ocsp_cache_update()).Times(1);
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).Times(1);
    security.handle_message(
        create_example_certificate_signed_request("", ocpp::v2::CertificateSigningUseEnum::V2GCertificate, request_id));
    EXPECT_THAT(requested, ::testing::ElementsAre(ocpp::v2::CertificateSigningUseEnum::V2GCertificate,
                                                  ocpp::v2::CertificateSigningUseEnum::V2G20Certificate));
}

TEST_F(SecurityTest, secc_leaf_expiry_check_requests_the_second_leaf_once_at_most_when_the_csms_rejects) {
    // a rejected SignCertificate.req frees the slot for the queued leaf; the queued request's own rejection does
    // not re-request the first leaf, which waits for the next check
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    set_bool_variable(this->device_model, ControllerComponentVariables::V2GCertificateInstallationEnabled, true);
    set_secc_csr_inputs();
    EXPECT_CALL(this->evse_security, get_leaf_expiry_days_count(_)).WillRepeatedly(Return(0));
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillRepeatedly(Return(sign_request_result));
    std::vector<ocpp::v2::CertificateSigningUseEnum> requested;
    std::optional<std::int32_t> request_id;
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillRepeatedly([&](const json& call, bool) {
        const auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        requested.push_back(request.certificateType.value());
        request_id = request.requestId;
    });

    security.check_secc_certificates_expiration();
    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Rejected));
    EXPECT_THAT(requested, ::testing::ElementsAre(ocpp::v2::CertificateSigningUseEnum::V2GCertificate,
                                                  ocpp::v2::CertificateSigningUseEnum::V2G20Certificate));

    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Rejected));
    EXPECT_THAT(requested, ::testing::ElementsAre(ocpp::v2::CertificateSigningUseEnum::V2GCertificate,
                                                  ocpp::v2::CertificateSigningUseEnum::V2G20Certificate));
}

TEST_F(SecurityTest, secc_leaf_expiry_check_queues_the_second_leaf_before_the_first_is_answered) {
    // the CSMS may reject the first request before the expiry check has returned from sending it
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    set_bool_variable(this->device_model, ControllerComponentVariables::V2GCertificateInstallationEnabled, true);
    set_secc_csr_inputs();
    EXPECT_CALL(this->evse_security, get_leaf_expiry_days_count(_)).WillRepeatedly(Return(0));
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillRepeatedly(Return(sign_request_result));
    std::vector<ocpp::v2::CertificateSigningUseEnum> requested;
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillRepeatedly([&](const json& call, bool) {
        requested.push_back(call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>().certificateType.value());
        if (requested.size() == 1) {
            security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Rejected));
        }
    });

    security.check_secc_certificates_expiration();
    EXPECT_THAT(requested, ::testing::ElementsAre(ocpp::v2::CertificateSigningUseEnum::V2GCertificate,
                                                  ocpp::v2::CertificateSigningUseEnum::V2G20Certificate));
}

TEST_F(SecurityTest, secc_leaf_expiry_check_skips_the_queued_leaf_when_it_is_not_due) {
    // the queued leaf's expiry is only evaluated once the slot is free, e.g. after it was renewed in between
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    set_bool_variable(this->device_model, ControllerComponentVariables::V2GCertificateInstallationEnabled, true);
    set_secc_csr_inputs();
    EXPECT_CALL(this->evse_security, get_leaf_expiry_days_count(ocpp::CertificateSigningUseEnum::V2GCertificate))
        .WillRepeatedly(Return(0));
    EXPECT_CALL(this->evse_security, get_leaf_expiry_days_count(ocpp::CertificateSigningUseEnum::V2G20Certificate))
        .WillRepeatedly(Return(100));
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillRepeatedly(Return(sign_request_result));
    std::vector<ocpp::v2::CertificateSigningUseEnum> requested;
    std::optional<std::int32_t> request_id;
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillRepeatedly([&](const json& call, bool) {
        const auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        requested.push_back(request.certificateType.value());
        request_id = request.requestId;
    });

    security.check_secc_certificates_expiration();
    ASSERT_THAT(requested, ::testing::ElementsAre(ocpp::v2::CertificateSigningUseEnum::V2GCertificate));

    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Rejected));
    EXPECT_THAT(requested, ::testing::ElementsAre(ocpp::v2::CertificateSigningUseEnum::V2GCertificate));
}

TEST_F(SecurityTest, secc_leaf_expiry_check_requests_the_v2g20_leaf_when_the_v2g_leaf_is_valid) {
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    set_bool_variable(this->device_model, ControllerComponentVariables::V2GCertificateInstallationEnabled, true);
    set_secc_csr_inputs();
    EXPECT_CALL(this->evse_security, get_leaf_expiry_days_count(ocpp::CertificateSigningUseEnum::V2GCertificate))
        .WillRepeatedly(Return(100));
    EXPECT_CALL(this->evse_security, get_leaf_expiry_days_count(ocpp::CertificateSigningUseEnum::V2G20Certificate))
        .WillRepeatedly(Return(0));
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillRepeatedly(Return(sign_request_result));
    std::vector<ocpp::v2::CertificateSigningUseEnum> requested;
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillRepeatedly([&requested](const json& call, bool) {
        requested.push_back(call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>().certificateType.value());
    });

    security.check_secc_certificates_expiration();
    EXPECT_THAT(requested, ::testing::ElementsAre(ocpp::v2::CertificateSigningUseEnum::V2G20Certificate));
}

TEST_F(SecurityTest, secc_leaf_expiry_check_moves_on_when_the_first_request_cannot_be_sent) {
    // A request that is not sent (here: the CSR cannot be generated) leaves nothing outstanding, so the other leaf
    // is requested in the same check instead of waiting for the next one
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    set_bool_variable(this->device_model, ControllerComponentVariables::V2GCertificateInstallationEnabled, true);
    set_secc_csr_inputs();
    EXPECT_CALL(this->evse_security, get_leaf_expiry_days_count(_)).WillRepeatedly(Return(0));
    ocpp::GetCertificateSignRequestResult csr_failed;
    csr_failed.status = GetCertificateSignRequestStatus::GenerationError;
    ocpp::GetCertificateSignRequestResult csr_ok;
    csr_ok.status = GetCertificateSignRequestStatus::Accepted;
    csr_ok.csr = "csr20";
    EXPECT_CALL(this->evse_security,
                generate_certificate_signing_request(ocpp::CertificateSigningUseEnum::V2GCertificate, _, _, _, _))
        .WillRepeatedly(Return(csr_failed));
    EXPECT_CALL(this->evse_security,
                generate_certificate_signing_request(ocpp::CertificateSigningUseEnum::V2G20Certificate, _, _, _, _))
        .WillRepeatedly(Return(csr_ok));
    EXPECT_CALL(security_event_callback_mock, Call(CiString<50>(ocpp::security_events::CSRGENERATIONFAILED), _));
    std::vector<ocpp::v2::CertificateSigningUseEnum> requested;
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillRepeatedly([&requested](const json& call, bool) {
        // the failed CSR also raises a SecurityEventNotification.req
        if (call[ocpp::CALL_ACTION] == "SignCertificate") {
            requested.push_back(call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>().certificateType.value());
        }
    });

    security.check_secc_certificates_expiration();
    EXPECT_THAT(requested, ::testing::ElementsAre(ocpp::v2::CertificateSigningUseEnum::V2G20Certificate));
}

TEST_F(SecurityTest, sign_certificate_request_manufacturer_cert_accepted) {
    // Try to sign manufacturer certificate request.
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrSeccId.component,
                                  ControllerComponentVariables::ISO15118CtrlrSeccId.variable.value(),
                                  AttributeEnum::Actual, "iso_testcommonname", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrOrganizationName.component,
                                  ControllerComponentVariables::ISO15118CtrlrOrganizationName.variable.value(),
                                  AttributeEnum::Actual, "iso_testOrganization", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrCountryName.component,
                                  ControllerComponentVariables::ISO15118CtrlrCountryName.variable.value(),
                                  AttributeEnum::Actual, "iso_testCountry", "test", true);
    this->device_model->set_value(ControllerComponentVariables::UseTPMSeccLeafCertificate.component,
                                  ControllerComponentVariables::UseTPMSeccLeafCertificate.variable.value(),
                                  AttributeEnum::Actual, "true", "test", true);

    // Which is accepted by 'evse security'.
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";

    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(
                                         ocpp::CertificateSigningUseEnum::ManufacturerCertificate, "iso_testCountry",
                                         "iso_testOrganization", "iso_testcommonname", true))
        .WillOnce(Return(sign_request_result));

    // This will send a 'SignCertificateRequest' to the CSMS.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([](const json& call, bool triggered) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        ASSERT_TRUE(request.certificateType.has_value());
        EXPECT_EQ(request.certificateType.value(), ocpp::v2::CertificateSigningUseEnum::V2GCertificate);
        EXPECT_EQ(request.csr, "csr");
        EXPECT_TRUE(triggered);
    });

    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ManufacturerCertificate, true);
}

TEST_F(SecurityTest, sign_certificate_request_v2g_no_common_name) {
    // Try to sign v2g certificate request, but the common name is not given.
    device_model_test_helper.remove_variable_from_db(
        ControllerComponentVariables::ISO15118CtrlrSeccId.component.name.get(), std::nullopt, std::nullopt,
        std::nullopt, ControllerComponentVariables::ISO15118CtrlrSeccId.variable->name.get(), std::nullopt);

    device_model = device_model_test_helper.get_device_model();
    const FunctionalBlockContext b{
        this->mock_dispatcher,       *this->device_model, this->connectivity_manager,    this->evse_manager,
        this->database_handler_mock, this->evse_security, this->component_state_manager, this->ocpp_version};
    Security s(b, message_queue, logging, ocsp_updater, security_event_callback_mock.AsStdFunction());

    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrOrganizationName.component,
                                  ControllerComponentVariables::ISO15118CtrlrOrganizationName.variable.value(),
                                  AttributeEnum::Actual, "iso_testOrganization", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrCountryName.component,
                                  ControllerComponentVariables::ISO15118CtrlrCountryName.variable.value(),
                                  AttributeEnum::Actual, "iso_testCountry", "test", true);
    this->device_model->set_value(ControllerComponentVariables::UseTPM.component,
                                  ControllerComponentVariables::UseTPM.variable.value(), AttributeEnum::Actual, "false",
                                  "test", true);

    // So the request will not be sent at all.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).Times(0);

    s.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2GCertificate, false);
}

TEST_F(SecurityTest, sign_certificate_request_v2g_no_organization) {
    // Try to sign v2g certificate request, but the organization is not given.
    device_model_test_helper.remove_variable_from_db(
        ControllerComponentVariables::ISO15118CtrlrOrganizationName.component.name.get(), std::nullopt, std::nullopt,
        std::nullopt, ControllerComponentVariables::ISO15118CtrlrOrganizationName.variable->name.get(), std::nullopt);

    device_model = device_model_test_helper.get_device_model();
    const FunctionalBlockContext b{
        this->mock_dispatcher,       *this->device_model, this->connectivity_manager,    this->evse_manager,
        this->database_handler_mock, this->evse_security, this->component_state_manager, this->ocpp_version};
    Security s(b, message_queue, logging, ocsp_updater, security_event_callback_mock.AsStdFunction());

    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrSeccId.component,
                                  ControllerComponentVariables::ISO15118CtrlrSeccId.variable.value(),
                                  AttributeEnum::Actual, "iso_testcommonname", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrCountryName.component,
                                  ControllerComponentVariables::ISO15118CtrlrCountryName.variable.value(),
                                  AttributeEnum::Actual, "iso_testCountry", "test", true);
    this->device_model->set_value(ControllerComponentVariables::UseTPM.component,
                                  ControllerComponentVariables::UseTPM.variable.value(), AttributeEnum::Actual, "false",
                                  "test", true);

    // So the request will not be sent at all.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).Times(0);

    s.sign_certificate_req(ocpp::CertificateSigningUseEnum::ManufacturerCertificate, false);
}

TEST_F(SecurityTest, sign_certificate_request_v2g_no_country) {
    // Try to sign v2g certificate request, but the country is not given.
    device_model_test_helper.remove_variable_from_db(
        ControllerComponentVariables::ISO15118CtrlrCountryName.component.name.get(), std::nullopt, std::nullopt,
        std::nullopt, ControllerComponentVariables::ISO15118CtrlrCountryName.variable->name.get(), std::nullopt);

    device_model = device_model_test_helper.get_device_model();
    const FunctionalBlockContext b{
        this->mock_dispatcher,       *this->device_model, this->connectivity_manager,    this->evse_manager,
        this->database_handler_mock, this->evse_security, this->component_state_manager, this->ocpp_version};
    Security s(b, message_queue, logging, ocsp_updater, security_event_callback_mock.AsStdFunction());

    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrSeccId.component,
                                  ControllerComponentVariables::ISO15118CtrlrSeccId.variable.value(),
                                  AttributeEnum::Actual, "iso_testcommonname", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrOrganizationName.component,
                                  ControllerComponentVariables::ISO15118CtrlrOrganizationName.variable.value(),
                                  AttributeEnum::Actual, "iso_testOrganization", "test", true);
    this->device_model->set_value(ControllerComponentVariables::UseTPM.component,
                                  ControllerComponentVariables::UseTPM.variable.value(), AttributeEnum::Actual, "false",
                                  "test", true);

    // So the request will not be sent at all.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).Times(0);

    s.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2GCertificate, false);
}

TEST_F(SecurityTest, security_event_notification_no_timestamp) {
    // Send security event notification, without giving a timestamp.
    // For testing purposes, store the current time.
    const DateTime timestamp_test_start = DateTime();

    // The security event notification request will be sent to the CSMS.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _))
        .WillOnce([&timestamp_test_start](const json& call, bool triggered) {
            auto request = call[ocpp::CALL_PAYLOAD].get<SecurityEventNotificationRequest>();
            EXPECT_EQ(request.get_type(), "SecurityEventNotification");
            EXPECT_EQ(request.type.get(), "test");
            EXPECT_EQ(request.techInfo->get(), "tech info!!");
            // Datetime must be somewhere between the start of the test and 'now'.
            DateTime now;
            // With the conversion from and to rfc3339 (for conversion to / from json), precision is lost. So we do the
            // same here, otherwise the test might fail.
            now.from_rfc3339(DateTime().to_rfc3339());
            EXPECT_LE(request.timestamp.to_time_point(), now.to_time_point());
            // With the conversion from and to rfc3339 (for conversion to / from json), precision is lost. So we do the
            // same here, otherwise the test might fail.
            DateTime start_time;
            start_time.from_rfc3339(timestamp_test_start.to_rfc3339());
            EXPECT_GE(request.timestamp.to_time_point(), start_time.to_time_point());
            EXPECT_FALSE(triggered);
        });

    // And the security event callback is called.
    EXPECT_CALL(security_event_callback_mock, Call(CiString<50>("test"), _));

    security.security_event_notification_req("test", "tech info!!", true, true, std::nullopt);
}

TEST_F(SecurityTest, security_event_notification_with_timestamp) {
    // Send security event notification, with a given timestamp.
    const auto timestamp = DateTime(date::utc_clock::now() - std::chrono::minutes(15));

    // The security event notification request will be sent to the CSMS.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([&timestamp](const json& call, bool triggered) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SecurityEventNotificationRequest>();
        EXPECT_EQ(request.get_type(), "SecurityEventNotification");
        EXPECT_EQ(request.type.get(), "test_with_given_timestamp");
        // Timestamp must be the exact timestamp we have given.
        EXPECT_EQ(request.timestamp.to_rfc3339(), timestamp.to_rfc3339());
        EXPECT_FALSE(triggered);
    });

    // And the security event callback is called.
    EXPECT_CALL(security_event_callback_mock, Call(CiString<50>("test_with_given_timestamp"), _));

    security.security_event_notification_req("test_with_given_timestamp", std::nullopt, true, true, timestamp);
}

TEST_F(SecurityTest, security_event_notification_not_critical) {
    // Trigger a not critical security event notification
    // Which will not send the security event to the CSMS.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).Times(0);

    // But it will call the security event callback.
    EXPECT_CALL(security_event_callback_mock, Call(CiString<50>("test"), _));

    security.security_event_notification_req("test", std::nullopt, true, false, std::nullopt);
}

TEST_F(SecurityTest, security_event_notification_not_critital_not_triggered_internally) {
    // Trigger a not critical security event that is not triggered internally.
    // Which will not be sent to the CSMS.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).Times(0);

    // And the callback is also not called.
    EXPECT_CALL(security_event_callback_mock, Call(CiString<50>("test"), _)).Times(0);

    security.security_event_notification_req("test", std::nullopt, false, false, std::nullopt);
}

TEST_F(SecurityTest, security_event_notification_not_triggered_internally) {
    // Trigger a critical security event.
    // Which will send a security event notification to the CSMS.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([&](const json& call, bool triggered) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SecurityEventNotificationRequest>();
        EXPECT_EQ(request.get_type(), "SecurityEventNotification");
        EXPECT_EQ(request.type.get(), "not_triggered_internally");
        EXPECT_FALSE(triggered);
    });

    // But when not triggered internally, the callback is not called.
    EXPECT_CALL(security_event_callback_mock, Call(_, _)).Times(0);

    security.security_event_notification_req("not_triggered_internally", std::nullopt, false, true, std::nullopt);
}

TEST_F(SecurityTest, security_event_notification_no_callback) {
    // Trigger a critical security event, but there is no callback to call.
    const FunctionalBlockContext b{
        this->mock_dispatcher,       *this->device_model, this->connectivity_manager,    this->evse_manager,
        this->database_handler_mock, this->evse_security, this->component_state_manager, this->ocpp_version};
    Security s(b, message_queue, logging, ocsp_updater, nullptr);

    // This will send a security event notification to the CSMS.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([&](const json& call, bool triggered) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SecurityEventNotificationRequest>();
        EXPECT_EQ(request.get_type(), "SecurityEventNotification");
        EXPECT_EQ(request.type.get(), "no_callback");
        EXPECT_FALSE(triggered);
    });

    // But the mock is not called, since it is not given in the constructor.
    EXPECT_CALL(security_event_callback_mock, Call(_, _)).Times(0);

    s.security_event_notification_req("no_callback", std::nullopt, true, true, std::nullopt);
}

TEST_F(SecurityTest, handle_sign_certificate_response_successful) {
    // Sign certificate and wait for certificate signed.
    timer_stub_reset_timeout_called_count();
    set_update_certificate_symlinks_enabled(this->device_model, true);
    set_security_profile(this->device_model, 1);
    this->device_model->set_value(ControllerComponentVariables::ChargeBoxSerialNumber.component,
                                  ControllerComponentVariables::ChargeBoxSerialNumber.variable.value(),
                                  AttributeEnum::Actual, "testserialnumber", "test", true);
    this->device_model->set_value(ControllerComponentVariables::OrganizationName.component,
                                  ControllerComponentVariables::OrganizationName.variable.value(),
                                  AttributeEnum::Actual, "testOrganization", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrCountryName.component,
                                  ControllerComponentVariables::ISO15118CtrlrCountryName.variable.value(),
                                  AttributeEnum::Actual, "testCountry", "test", true);
    this->device_model->set_value(ControllerComponentVariables::UseTPM.component,
                                  ControllerComponentVariables::UseTPM.variable.value(), AttributeEnum::Actual, "false",
                                  "test", true);
    this->device_model->set_value(ControllerComponentVariables::CertSigningWaitMinimum.component,
                                  ControllerComponentVariables::CertSigningWaitMinimum.variable.value(),
                                  AttributeEnum::Actual, "1", "test", true);
    this->device_model->set_value(ControllerComponentVariables::CertSigningRepeatTimes.component,
                                  ControllerComponentVariables::CertSigningRepeatTimes.variable.value(),
                                  AttributeEnum::Actual, "2", "test", true);

    // The 'sign_certificate_req' will send a 'sign certificate request' to the CSMS.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([](const json& call, bool triggered) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        ASSERT_TRUE(request.certificateType.has_value());
        EXPECT_EQ(request.certificateType.value(), ocpp::v2::CertificateSigningUseEnum::ChargingStationCertificate);
        EXPECT_EQ(request.csr, "csr");
        EXPECT_FALSE(triggered);
    });

    // First do a request.
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";

    EXPECT_CALL(this->evse_security,
                generate_certificate_signing_request(ocpp::CertificateSigningUseEnum::ChargingStationCertificate,
                                                     "testCountry", "testOrganization", "testserialnumber", false))
        .WillOnce(Return(sign_request_result));

    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate, false);

    // Then the response is processed.
    const ocpp::EnhancedMessage<MessageType> response =
        create_example_sign_certificate_response(GenericStatusEnum::Accepted);

    security.handle_message(response);
    EXPECT_GE(timer_stub_get_timeout_called_count(), 1);

    // Leaf certificate should be updated.
    EXPECT_CALL(evse_security, update_leaf_certificate("", ocpp::CertificateSigningUseEnum::ChargingStationCertificate))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));

    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_));

    security.handle_message(create_example_certificate_signed_request("", std::nullopt));
}

TEST_F(SecurityTest, handle_sign_certificate_response_no_response) {
    // Sign certificate and wait for certificate signed, but call callback of timer instead (simulating that
    // certificate signed request is never called).
    timer_stub_reset_timeout_called_count();
    timer_stub_reset_callback();
    set_update_certificate_symlinks_enabled(this->device_model, true);
    set_security_profile(this->device_model, 1);
    this->device_model->set_value(ControllerComponentVariables::ChargeBoxSerialNumber.component,
                                  ControllerComponentVariables::ChargeBoxSerialNumber.variable.value(),
                                  AttributeEnum::Actual, "testserialnumber", "test", true);
    this->device_model->set_value(ControllerComponentVariables::OrganizationName.component,
                                  ControllerComponentVariables::OrganizationName.variable.value(),
                                  AttributeEnum::Actual, "testOrganization", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrCountryName.component,
                                  ControllerComponentVariables::ISO15118CtrlrCountryName.variable.value(),
                                  AttributeEnum::Actual, "testCountry", "test", true);
    this->device_model->set_value(ControllerComponentVariables::UseTPM.component,
                                  ControllerComponentVariables::UseTPM.variable.value(), AttributeEnum::Actual, "false",
                                  "test", true);
    this->device_model->set_value(ControllerComponentVariables::CertSigningWaitMinimum.component,
                                  ControllerComponentVariables::CertSigningWaitMinimum.variable.value(),
                                  AttributeEnum::Actual, "1", "test", true);
    this->device_model->set_value(ControllerComponentVariables::CertSigningRepeatTimes.component,
                                  ControllerComponentVariables::CertSigningRepeatTimes.variable.value(),
                                  AttributeEnum::Actual, "2", "test", true);

    // The 'sign_certificate_req' will send a 'sign certificate request' to the CSMS.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillRepeatedly([](const json& call, bool triggered) {
        auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        ASSERT_TRUE(request.certificateType.has_value());
        EXPECT_EQ(request.certificateType.value(), ocpp::v2::CertificateSigningUseEnum::ChargingStationCertificate);
        EXPECT_EQ(request.csr, "csr");
        EXPECT_FALSE(triggered);
    });

    // First do a request.
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";

    EXPECT_CALL(this->evse_security,
                generate_certificate_signing_request(ocpp::CertificateSigningUseEnum::ChargingStationCertificate,
                                                     "testCountry", "testOrganization", "testserialnumber", false))
        .WillOnce(Return(sign_request_result));

    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate, false);

    // Then the response is processed.
    const ocpp::EnhancedMessage<MessageType> response =
        create_example_sign_certificate_response(GenericStatusEnum::Accepted);

    security.handle_message(response);
    EXPECT_GE(timer_stub_get_timeout_called_count(), 1);

    // Leaf certificate should be updated.
    ON_CALL(evse_security, update_leaf_certificate("", ocpp::CertificateSigningUseEnum::ChargingStationCertificate))
        .WillByDefault(Return(ocpp::InstallCertificateResult::Accepted));

    EXPECT_CALL(this->evse_security,
                generate_certificate_signing_request(ocpp::CertificateSigningUseEnum::ChargingStationCertificate,
                                                     "testCountry", "testOrganization", "testserialnumber", false))
        .WillOnce(Return(sign_request_result));

    // Timeout is over, callback is called.
    timer_stub_get_callback()();
}

TEST_F(SecurityTest, handle_sign_certificate_response_backoff_values) {
    // Verify the exponential backoff sequence: with CertSigningWaitMinimum=30 and CertSigningRepeatTimes=2,
    // first wait should be 30s, second wait 60s, then stop.
    timer_stub_reset_timeout_called_count();
    timer_stub_reset_callback();
    timer_stub_reset_timeout_interval();
    set_update_certificate_symlinks_enabled(this->device_model, true);
    set_security_profile(this->device_model, 1);
    this->device_model->set_value(ControllerComponentVariables::ChargeBoxSerialNumber.component,
                                  ControllerComponentVariables::ChargeBoxSerialNumber.variable.value(),
                                  AttributeEnum::Actual, "testserialnumber", "test", true);
    this->device_model->set_value(ControllerComponentVariables::OrganizationName.component,
                                  ControllerComponentVariables::OrganizationName.variable.value(),
                                  AttributeEnum::Actual, "testOrganization", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrCountryName.component,
                                  ControllerComponentVariables::ISO15118CtrlrCountryName.variable.value(),
                                  AttributeEnum::Actual, "testCountry", "test", true);
    this->device_model->set_value(ControllerComponentVariables::UseTPM.component,
                                  ControllerComponentVariables::UseTPM.variable.value(), AttributeEnum::Actual, "false",
                                  "test", true);
    this->device_model->set_value(ControllerComponentVariables::CertSigningWaitMinimum.component,
                                  ControllerComponentVariables::CertSigningWaitMinimum.variable.value(),
                                  AttributeEnum::Actual, "30", "test", true);
    this->device_model->set_value(ControllerComponentVariables::CertSigningRepeatTimes.component,
                                  ControllerComponentVariables::CertSigningRepeatTimes.variable.value(),
                                  AttributeEnum::Actual, "2", "test", true);

    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";

    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillRepeatedly([](const json& call, bool triggered) {
        // Accept all SignCertificate.req dispatches
    });
    EXPECT_CALL(this->evse_security,
                generate_certificate_signing_request(ocpp::CertificateSigningUseEnum::ChargingStationCertificate,
                                                     "testCountry", "testOrganization", "testserialnumber", false))
        .WillRepeatedly(Return(sign_request_result));

    // Initial sign_certificate_req + Accepted response
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate, false);
    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Accepted));

    // First timeout should be 30s (CertSigningWaitMinimum * 2^0)
    EXPECT_EQ(timer_stub_get_timeout_interval_ms(), 30000);

    // Fire timeout callback → triggers retry → feed new Accepted response → new timer
    timer_stub_reset_timeout_interval();
    timer_stub_get_callback()(); // increments csr_attempt to 2
    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Accepted));

    // Second timeout should be 60s (CertSigningWaitMinimum * 2^1)
    EXPECT_EQ(timer_stub_get_timeout_interval_ms(), 60000);

    // Fire timeout callback again → csr_attempt becomes 3 > RepeatTimes(2) → should stop
    timer_stub_reset_timeout_called_count();
    timer_stub_reset_timeout_interval();
    timer_stub_get_callback()(); // increments csr_attempt to 3
    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Accepted));

    // Timer should not have been restarted (csr_attempt > CertSigningRepeatTimes)
    EXPECT_EQ(timer_stub_get_timeout_called_count(), 0);
    EXPECT_EQ(timer_stub_get_timeout_interval_ms(), 0);
}

TEST_F(SecurityTest, handle_sign_certificate_response_backoff_floor) {
    // Verify the 10s safety floor: with CertSigningWaitMinimum=0, the floor of 10s should apply.
    timer_stub_reset_timeout_called_count();
    timer_stub_reset_callback();
    timer_stub_reset_timeout_interval();
    set_update_certificate_symlinks_enabled(this->device_model, true);
    set_security_profile(this->device_model, 1);
    this->device_model->set_value(ControllerComponentVariables::ChargeBoxSerialNumber.component,
                                  ControllerComponentVariables::ChargeBoxSerialNumber.variable.value(),
                                  AttributeEnum::Actual, "testserialnumber", "test", true);
    this->device_model->set_value(ControllerComponentVariables::OrganizationName.component,
                                  ControllerComponentVariables::OrganizationName.variable.value(),
                                  AttributeEnum::Actual, "testOrganization", "test", true);
    this->device_model->set_value(ControllerComponentVariables::ISO15118CtrlrCountryName.component,
                                  ControllerComponentVariables::ISO15118CtrlrCountryName.variable.value(),
                                  AttributeEnum::Actual, "testCountry", "test", true);
    this->device_model->set_value(ControllerComponentVariables::UseTPM.component,
                                  ControllerComponentVariables::UseTPM.variable.value(), AttributeEnum::Actual, "false",
                                  "test", true);
    this->device_model->set_value(ControllerComponentVariables::CertSigningWaitMinimum.component,
                                  ControllerComponentVariables::CertSigningWaitMinimum.variable.value(),
                                  AttributeEnum::Actual, "0", "test", true);
    this->device_model->set_value(ControllerComponentVariables::CertSigningRepeatTimes.component,
                                  ControllerComponentVariables::CertSigningRepeatTimes.variable.value(),
                                  AttributeEnum::Actual, "1", "test", true);

    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";

    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillRepeatedly([](const json& call, bool triggered) {
        // Accept all SignCertificate.req dispatches
    });
    EXPECT_CALL(this->evse_security,
                generate_certificate_signing_request(ocpp::CertificateSigningUseEnum::ChargingStationCertificate,
                                                     "testCountry", "testOrganization", "testserialnumber", false))
        .WillRepeatedly(Return(sign_request_result));

    // Initial sign_certificate_req + Accepted response
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate, false);
    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Accepted));

    // First timeout should be 10s (max(10, 0) * 2^0 = 10s floor)
    EXPECT_EQ(timer_stub_get_timeout_interval_ms(), 10000);
}

/// \brief Device model without CertSigningWaitMinimum, so no retry timer can be armed for an awaited
/// CertificateSigned.req .
class SecurityWithoutCertSigningWaitMinimumTest : public SecurityTest {
protected:
    SecurityWithoutCertSigningWaitMinimumTest() : SecurityTest({"CertSigningWaitMinimum"}) {
    }
};

/// \brief Device model without CertSigningRepeatTimes, so no retry timer can be armed for an awaited
/// CertificateSigned.req .
class SecurityWithoutCertSigningRepeatTimesTest : public SecurityTest {
protected:
    SecurityWithoutCertSigningRepeatTimesTest() : SecurityTest({"CertSigningRepeatTimes"}) {
    }
};

namespace {
std::int32_t capture_request_id(const json& call) {
    return call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>().requestId.value_or(-1);
}

void expect_certificate_signed_status(MockMessageDispatcher& dispatcher, const CertificateSignedStatusEnum status) {
    EXPECT_CALL(dispatcher, dispatch_call_result(_)).WillOnce([status](const json& call_result) {
        EXPECT_EQ(call_result[ocpp::CALLRESULT_PAYLOAD].get<CertificateSignedResponse>().status, status);
    });
}
} // namespace

TEST_F(SecurityWithoutCertSigningWaitMinimumTest, late_certificate_signed_answers_the_request_given_up_on) {
    // Without a retry timer the request is no longer awaited once accepted, so it does not block new requests, but
    // the CSMS's CertificateSigned.req for it still carries its requestId (A02.FR.24) and is installed
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    set_security_profile(this->device_model, 1);
    set_charging_station_csr_inputs();
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillOnce(Return(sign_request_result));
    std::int32_t request_id = -1;
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([&](const json& call, bool) {
        request_id = capture_request_id(call);
    });
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate);
    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Accepted));
    EXPECT_FALSE(
        security.is_sign_certificate_possible(ocpp::CertificateSigningUseEnum::ChargingStationCertificate).has_value());

    EXPECT_CALL(evse_security, update_leaf_certificate("", ocpp::CertificateSigningUseEnum::ChargingStationCertificate))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));
    expect_certificate_signed_status(mock_dispatcher, CertificateSignedStatusEnum::Accepted);
    security.handle_message(create_example_certificate_signed_request(
        "", ocpp::v2::CertificateSigningUseEnum::ChargingStationCertificate, request_id));

    // answered once: a repetition is unknown
    expect_certificate_signed_status(mock_dispatcher, CertificateSignedStatusEnum::Rejected);
    security.handle_message(create_example_certificate_signed_request(
        "", ocpp::v2::CertificateSigningUseEnum::ChargingStationCertificate, request_id));
}

TEST_F(SecurityWithoutCertSigningWaitMinimumTest, request_given_up_on_is_superseded_by_the_next_request) {
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    set_security_profile(this->device_model, 1);
    set_charging_station_csr_inputs();
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillRepeatedly(Return(sign_request_result));
    std::vector<std::int32_t> request_ids;
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillRepeatedly([&](const json& call, bool) {
        request_ids.push_back(capture_request_id(call));
    });
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate);
    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Accepted));
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate);
    ASSERT_EQ(request_ids.size(), 2);

    EXPECT_CALL(evse_security, update_leaf_certificate(_, _)).Times(0);
    expect_certificate_signed_status(mock_dispatcher, CertificateSignedStatusEnum::Rejected);
    security.handle_message(create_example_certificate_signed_request(
        "", ocpp::v2::CertificateSigningUseEnum::ChargingStationCertificate, request_ids[0]));
}

TEST_F(SecurityWithoutCertSigningWaitMinimumTest,
       late_certificate_signed_without_type_installs_as_the_request_given_up_on) {
    // OCPP 2.0.1 has no requestId; an untyped late answer is for the request given up on, not the CSMS client
    set_secc_csr_inputs();
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillOnce(Return(sign_request_result));
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).Times(1);
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2GCertificate);
    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Accepted));

    EXPECT_CALL(evse_security, update_leaf_certificate("", ocpp::CertificateSigningUseEnum::V2GCertificate))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));
    EXPECT_CALL(ocsp_updater, trigger_ocsp_cache_update()).Times(1);
    expect_certificate_signed_status(mock_dispatcher, CertificateSignedStatusEnum::Accepted);
    security.handle_message(create_example_certificate_signed_request("", std::nullopt));
}

TEST_F(SecurityTest, retry_that_cannot_be_sent_keeps_the_previous_request_answerable) {
    // The retry's CSR fails: nothing new is outstanding, and the previous request still gets its answer installed
    // under its own type
    timer_stub_reset_timeout_called_count();
    timer_stub_reset_callback();
    timer_stub_reset_timeout_interval();
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    set_secc_csr_inputs();
    this->device_model->set_value(ControllerComponentVariables::CertSigningWaitMinimum.component,
                                  ControllerComponentVariables::CertSigningWaitMinimum.variable.value(),
                                  AttributeEnum::Actual, "30", "test", true);
    this->device_model->set_value(ControllerComponentVariables::CertSigningRepeatTimes.component,
                                  ControllerComponentVariables::CertSigningRepeatTimes.variable.value(),
                                  AttributeEnum::Actual, "2", "test", true);
    ocpp::GetCertificateSignRequestResult csr_ok;
    csr_ok.status = GetCertificateSignRequestStatus::Accepted;
    csr_ok.csr = "csr";
    ocpp::GetCertificateSignRequestResult csr_failed;
    csr_failed.status = GetCertificateSignRequestStatus::GenerationError;
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillOnce(Return(csr_ok))
        .WillOnce(Return(csr_failed));
    EXPECT_CALL(security_event_callback_mock, Call(CiString<50>(ocpp::security_events::CSRGENERATIONFAILED), _));
    std::vector<std::int32_t> request_ids;
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillRepeatedly([&](const json& call, bool) {
        if (call[ocpp::CALL_ACTION] == "SignCertificate") {
            request_ids.push_back(capture_request_id(call));
        }
    });

    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2GCertificate);
    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Accepted));
    timer_stub_get_callback()();
    ASSERT_EQ(request_ids.size(), 1);
    EXPECT_FALSE(security.is_sign_certificate_possible(ocpp::CertificateSigningUseEnum::V2GCertificate).has_value());

    EXPECT_CALL(evse_security, update_leaf_certificate("", ocpp::CertificateSigningUseEnum::V2GCertificate))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));
    EXPECT_CALL(ocsp_updater, trigger_ocsp_cache_update()).Times(1);
    expect_certificate_signed_status(mock_dispatcher, CertificateSignedStatusEnum::Accepted);
    security.handle_message(create_example_certificate_signed_request("", std::nullopt, request_ids[0]));
}

TEST_F(SecurityTest, retry_that_cannot_be_sent_restarts_the_attempt_count) {
    // the next request after a retry that could not be sent waits CertSigningWaitMinimum again, not a doubled time
    timer_stub_reset_timeout_called_count();
    timer_stub_reset_callback();
    timer_stub_reset_timeout_interval();
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    set_secc_csr_inputs();
    this->device_model->set_value(ControllerComponentVariables::CertSigningWaitMinimum.component,
                                  ControllerComponentVariables::CertSigningWaitMinimum.variable.value(),
                                  AttributeEnum::Actual, "30", "test", true);
    this->device_model->set_value(ControllerComponentVariables::CertSigningRepeatTimes.component,
                                  ControllerComponentVariables::CertSigningRepeatTimes.variable.value(),
                                  AttributeEnum::Actual, "2", "test", true);
    ocpp::GetCertificateSignRequestResult csr_ok;
    csr_ok.status = GetCertificateSignRequestStatus::Accepted;
    csr_ok.csr = "csr";
    ocpp::GetCertificateSignRequestResult csr_failed;
    csr_failed.status = GetCertificateSignRequestStatus::GenerationError;
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillOnce(Return(csr_ok))
        .WillOnce(Return(csr_failed))
        .WillOnce(Return(csr_ok));
    EXPECT_CALL(security_event_callback_mock, Call(CiString<50>(ocpp::security_events::CSRGENERATIONFAILED), _));
    std::vector<std::int32_t> request_ids;
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillRepeatedly([&](const json& call, bool) {
        if (call[ocpp::CALL_ACTION] == "SignCertificate") {
            request_ids.push_back(capture_request_id(call));
        }
    });

    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2GCertificate);
    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Accepted));
    timer_stub_get_callback()();
    ASSERT_EQ(request_ids.size(), 1);

    timer_stub_reset_timeout_interval();
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2GCertificate);
    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Accepted));
    EXPECT_EQ(timer_stub_get_timeout_interval_ms(), 30000);
}

TEST_F(SecurityTest, v2g20_retry_is_not_sent_on_an_ocpp_201_connection) {
    // A retry (or queued renewal) can fire after the connection switched to OCPP 2.0.1, whose schema lacks
    // V2G20Certificate
    timer_stub_reset_callback();
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    set_secc_csr_inputs();
    this->device_model->set_value(ControllerComponentVariables::CertSigningWaitMinimum.component,
                                  ControllerComponentVariables::CertSigningWaitMinimum.variable.value(),
                                  AttributeEnum::Actual, "30", "test", true);
    this->device_model->set_value(ControllerComponentVariables::CertSigningRepeatTimes.component,
                                  ControllerComponentVariables::CertSigningRepeatTimes.variable.value(),
                                  AttributeEnum::Actual, "2", "test", true);
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillOnce(Return(sign_request_result));
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).Times(1);
    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::V2G20Certificate);
    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Accepted));

    this->ocpp_version = ocpp::OcppProtocolVersion::v201;
    timer_stub_get_callback()();
    EXPECT_FALSE(security.is_sign_certificate_possible(ocpp::CertificateSigningUseEnum::V2GCertificate).has_value());
}

TEST_F(SecurityTest, late_certificate_signed_after_the_last_retry_is_installed) {
    // With CertSigningRepeatTimes=2 the third request is not retried; its answer arrives after that decision
    timer_stub_reset_timeout_called_count();
    timer_stub_reset_callback();
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    set_security_profile(this->device_model, 1);
    set_charging_station_csr_inputs();
    this->device_model->set_value(ControllerComponentVariables::CertSigningWaitMinimum.component,
                                  ControllerComponentVariables::CertSigningWaitMinimum.variable.value(),
                                  AttributeEnum::Actual, "30", "test", true);
    this->device_model->set_value(ControllerComponentVariables::CertSigningRepeatTimes.component,
                                  ControllerComponentVariables::CertSigningRepeatTimes.variable.value(),
                                  AttributeEnum::Actual, "2", "test", true);
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillRepeatedly(Return(sign_request_result));
    std::vector<std::int32_t> request_ids;
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillRepeatedly([&](const json& call, bool) {
        request_ids.push_back(capture_request_id(call));
    });

    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate);
    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Accepted));
    timer_stub_get_callback()();
    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Accepted));
    timer_stub_get_callback()();
    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Accepted));
    ASSERT_EQ(request_ids.size(), 3);

    EXPECT_CALL(evse_security, update_leaf_certificate("", ocpp::CertificateSigningUseEnum::ChargingStationCertificate))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));
    expect_certificate_signed_status(mock_dispatcher, CertificateSignedStatusEnum::Accepted);
    security.handle_message(create_example_certificate_signed_request(
        "", ocpp::v2::CertificateSigningUseEnum::ChargingStationCertificate, request_ids[2]));
}

TEST_F(SecurityWithoutCertSigningWaitMinimumTest, secc_leaf_expiry_check_alternates_the_leaf_that_goes_first) {
    // Without a retry timer the CSMS may still answer an accepted SignCertificate.req, so the second leaf is not
    // requested in between and waits for the next check. A CSMS that never issues the -2 leaf must not starve the
    // -20 leaf, hence the leaf that goes first alternates.
    this->ocpp_version = ocpp::OcppProtocolVersion::v21;
    set_bool_variable(this->device_model, ControllerComponentVariables::V2GCertificateInstallationEnabled, true);
    set_secc_csr_inputs();
    EXPECT_CALL(this->evse_security, get_leaf_expiry_days_count(_)).WillRepeatedly(Return(0));
    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";
    EXPECT_CALL(this->evse_security, generate_certificate_signing_request(_, _, _, _, _))
        .WillRepeatedly(Return(sign_request_result));
    std::vector<ocpp::v2::CertificateSigningUseEnum> requested;
    std::optional<std::int32_t> request_id;
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillRepeatedly([&](const json& call, bool) {
        const auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        requested.push_back(request.certificateType.value());
        request_id = request.requestId;
    });

    security.check_secc_certificates_expiration();
    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Accepted));
    EXPECT_THAT(requested, ::testing::ElementsAre(ocpp::v2::CertificateSigningUseEnum::V2GCertificate));

    security.check_secc_certificates_expiration();
    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Accepted));
    EXPECT_THAT(requested, ::testing::ElementsAre(ocpp::v2::CertificateSigningUseEnum::V2GCertificate,
                                                  ocpp::v2::CertificateSigningUseEnum::V2G20Certificate));

    security.check_secc_certificates_expiration();
    EXPECT_THAT(requested, ::testing::ElementsAre(ocpp::v2::CertificateSigningUseEnum::V2GCertificate,
                                                  ocpp::v2::CertificateSigningUseEnum::V2G20Certificate,
                                                  ocpp::v2::CertificateSigningUseEnum::V2GCertificate));
}

TEST_F(SecurityWithoutCertSigningWaitMinimumTest, sign_certificate_response_does_not_block_later_requests) {
    // Without CertSigningWaitMinimum no retry timer is armed, so nothing else will ever clear the awaited state.
    // Leaving it set silences every later SignCertificate.req for the lifetime of the process.
    timer_stub_reset_timeout_called_count();
    set_charging_station_csr_inputs();

    ASSERT_FALSE(
        this->device_model->get_optional_value<int>(ControllerComponentVariables::CertSigningWaitMinimum).has_value());

    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";
    EXPECT_CALL(this->evse_security,
                generate_certificate_signing_request(ocpp::CertificateSigningUseEnum::ChargingStationCertificate,
                                                     "testCountry", "testOrganization", "testserialnumber", false))
        .Times(2)
        .WillRepeatedly(Return(sign_request_result));

    // Both the initial request and the one issued after the response must reach the CSMS.
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).Times(2);

    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate, false);
    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Accepted));

    EXPECT_EQ(timer_stub_get_timeout_called_count(), 0);

    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate, false);
}

TEST_F(SecurityWithoutCertSigningRepeatTimesTest, sign_certificate_response_does_not_block_later_requests) {
    // Same wedge as the CertSigningWaitMinimum case, reached through the second early return.
    timer_stub_reset_timeout_called_count();
    set_charging_station_csr_inputs();

    ASSERT_FALSE(
        this->device_model->get_optional_value<int>(ControllerComponentVariables::CertSigningRepeatTimes).has_value());

    ocpp::GetCertificateSignRequestResult sign_request_result;
    sign_request_result.status = GetCertificateSignRequestStatus::Accepted;
    sign_request_result.csr = "csr";
    EXPECT_CALL(this->evse_security,
                generate_certificate_signing_request(ocpp::CertificateSigningUseEnum::ChargingStationCertificate,
                                                     "testCountry", "testOrganization", "testserialnumber", false))
        .Times(2)
        .WillRepeatedly(Return(sign_request_result));

    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).Times(2);

    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate, false);
    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Accepted));

    EXPECT_EQ(timer_stub_get_timeout_called_count(), 0);

    security.sign_certificate_req(ocpp::CertificateSigningUseEnum::ChargingStationCertificate, false);
}

class SecurityPolicyCertificateTest : public SecurityTest {
protected:
    static constexpr auto PQC_LEAF = ocpp::CertificateSigningUseEnum::ChargingStationPqcCertificate;

    void SetUp() override {
        set_charging_station_csr_inputs();
        set_security_profile(device_model, 3);
        const auto& policy = ControllerComponentVariables::SecurityPolicy;
        ASSERT_EQ(device_model->set_value(policy.component, policy.variable.value(), AttributeEnum::Actual,
                                          "OCPP-PQC-2026", "test"),
                  SetVariableStatusEnum::Accepted);
        set_pqc_leaf_status(GetCertificateInfoStatus::NotFound);
    }

    void set_pqc_leaf_status(GetCertificateInfoStatus status) {
        ocpp::GetCertificateInfoResult result;
        result.status = status;
        ON_CALL(evse_security, get_leaf_certificate_info(PQC_LEAF, _)).WillByDefault(Return(result));
        EXPECT_CALL(evse_security, get_leaf_certificate_info(PQC_LEAF, _)).Times(::testing::AnyNumber());
    }

    void expect_csr(GetCertificateSignRequestStatus status) {
        ocpp::GetCertificateSignRequestResult result;
        result.status = status;
        result.csr = std::string(7400, 'x'); // the size of a CSR for ML-DSA-65
        EXPECT_CALL(evse_security, generate_certificate_signing_request(PQC_LEAF, _, _, _, _)).WillOnce(Return(result));
    }
};

TEST_F(SecurityPolicyCertificateTest, RequestsTheMissingCertificateBeforeReconnecting) {
    expect_csr(GetCertificateSignRequestStatus::Accepted);
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).WillOnce([](const json& call, bool) {
        const auto request = call[ocpp::CALL_PAYLOAD].get<SignCertificateRequest>();
        EXPECT_EQ(request.certificateType, ocpp::v2::CertificateSigningUseEnum::ChargingStationCertificate);
        EXPECT_EQ(request.csr.get().size(), 7400);
    });
    EXPECT_CALL(connectivity_manager, on_security_policy_changed()).Times(0);
    security.apply_security_policy();

    EXPECT_CALL(connectivity_manager, cancel_security_policy_change()).Times(0);
    EXPECT_CALL(evse_security, update_leaf_certificate("chain", PQC_LEAF))
        .WillOnce(Return(ocpp::InstallCertificateResult::Accepted));
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_));
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).Times(::testing::AnyNumber());
    EXPECT_CALL(security_event_callback_mock, Call(_, _)).Times(::testing::AnyNumber());
    security.handle_message(create_example_certificate_signed_request(
        "chain", ocpp::v2::CertificateSigningUseEnum::ChargingStationCertificate));
}

TEST_F(SecurityPolicyCertificateTest, IsCancelledWhenTheCsmsRejectsTheRequest) {
    expect_csr(GetCertificateSignRequestStatus::Accepted);
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _));
    security.apply_security_policy();

    EXPECT_CALL(connectivity_manager, cancel_security_policy_change());
    security.handle_message(create_example_sign_certificate_response(GenericStatusEnum::Rejected));
}

TEST_F(SecurityPolicyCertificateTest, IsCancelledWhenNoKeyCanBeGenerated) {
    expect_csr(GetCertificateSignRequestStatus::KeyGenError);
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).Times(::testing::AnyNumber());
    EXPECT_CALL(security_event_callback_mock, Call(_, _)).Times(::testing::AnyNumber());
    EXPECT_CALL(connectivity_manager, cancel_security_policy_change());
    security.apply_security_policy();
}

TEST_F(SecurityPolicyCertificateTest, IsCancelledWhenTheCertificateIsInvalid) {
    expect_csr(GetCertificateSignRequestStatus::Accepted);
    EXPECT_CALL(mock_dispatcher, dispatch_call(_, _)).Times(::testing::AnyNumber());
    EXPECT_CALL(security_event_callback_mock, Call(_, _)).Times(::testing::AnyNumber());
    security.apply_security_policy();

    EXPECT_CALL(evse_security, update_leaf_certificate("classical", PQC_LEAF))
        .WillOnce(Return(ocpp::InstallCertificateResult::InvalidFormat));
    EXPECT_CALL(mock_dispatcher, dispatch_call_result(_));
    EXPECT_CALL(connectivity_manager, cancel_security_policy_change());
    security.handle_message(create_example_certificate_signed_request("classical"));
}

TEST_F(SecurityPolicyCertificateTest, ReconnectsIfTheCertificateIsInstalled) {
    set_pqc_leaf_status(GetCertificateInfoStatus::Accepted);
    std::promise<void> reconnected;
    EXPECT_CALL(connectivity_manager, on_security_policy_changed()).WillOnce([&reconnected]() {
        reconnected.set_value();
    });
    EXPECT_CALL(connectivity_manager, is_websocket_connected()).Times(::testing::AnyNumber());
    EXPECT_CALL(evse_security, generate_certificate_signing_request(_, _, _, _, _)).Times(0);

    message_queue.start();
    message_queue.set_registration_status_accepted();
    message_queue.resume(std::chrono::seconds(0));
    security.apply_security_policy();
    EXPECT_EQ(reconnected.get_future().wait_for(std::chrono::seconds(1)), std::future_status::ready);
    message_queue.stop();
}
