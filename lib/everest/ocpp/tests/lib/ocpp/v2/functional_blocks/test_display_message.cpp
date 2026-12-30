// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <component_state_manager_mock.hpp>
#include <connectivity_manager_mock.hpp>
#include <device_model_test_helper.hpp>
#include <evse_manager_fake.hpp>
#include <evse_security_mock.hpp>
#include <message_dispatcher_mock.hpp>
#include <mocks/database_handler_mock.hpp>

#include <ocpp/v2/ctrlr_component_variables.hpp>
#include <ocpp/v2/device_model.hpp>
#include <ocpp/v2/functional_blocks/display_message.hpp>
#include <ocpp/v2/functional_blocks/functional_block_context.hpp>
#include <ocpp/v2/messages/ClearDisplayMessage.hpp>
#include <ocpp/v2/messages/GetDisplayMessages.hpp>
#include <ocpp/v2/messages/SetDisplayMessage.hpp>

using namespace ocpp::v2;
using ::testing::_;
using ::testing::NiceMock;

namespace {

// The languages of DisplayMessageCtrlr.Language are en_US, de and nl
class DisplayMessageLanguageTest : public ::testing::TestWithParam<ocpp::OcppProtocolVersion> {
protected:
    DeviceModelTestHelper dm_helper;
    NiceMock<MockMessageDispatcher> mock_dispatcher;
    NiceMock<ocpp::ConnectivityManagerMock> connectivity_manager;
    NiceMock<DatabaseHandlerMock> db_handler;
    ocpp::EvseSecurityMock evse_security;
    NiceMock<ComponentStateManagerMock> component_state_manager;
    EvseManagerFake evse_manager{1};
    std::atomic<ocpp::OcppProtocolVersion> ocpp_version{GetParam()};
    FunctionalBlockContext context{
        mock_dispatcher, *dm_helper.get_device_model(), connectivity_manager, evse_manager, db_handler,
        evse_security,   component_state_manager,       ocpp_version};
    int displayed{0};
    DisplayMessageBlock display_message{
        context, [](const GetDisplayMessagesRequest&) { return std::vector<ocpp::DisplayMessage>{}; },
        [this](const std::vector<ocpp::DisplayMessage>&) {
            this->displayed++;
            SetDisplayMessageResponse response;
            response.status = DisplayMessageStatusEnum::Accepted;
            return response;
        },
        [](const ClearDisplayMessageRequest&) { return ClearDisplayMessageResponse{}; }};

    void SetUp() override {
        const auto& available = ControllerComponentVariables::DisplayMessageCtrlrAvailable;
        ASSERT_EQ(dm_helper.get_device_model()->set_value(available.component, available.variable.value(),
                                                          AttributeEnum::Actual, "true", "test", true),
                  SetVariableStatusEnum::Accepted);
    }

    static MessageContent content(const std::optional<std::string>& language) {
        MessageContent message;
        message.format = MessageFormatEnum::UTF8;
        message.content = "text";
        if (language.has_value()) {
            message.language = language.value();
        }
        return message;
    }

    std::string set_message(const MessageContent& message,
                            const std::optional<std::vector<MessageContent>>& extra = std::nullopt) {
        SetDisplayMessageRequest request;
        request.message.id = 1;
        request.message.priority = MessagePriorityEnum::NormalCycle;
        request.message.message = message;
        request.message.messageExtra = extra;
        ocpp::EnhancedMessage<MessageType> enhanced_message;
        enhanced_message.messageType = MessageType::SetDisplayMessage;
        enhanced_message.message = ocpp::Call<SetDisplayMessageRequest>(request);

        std::string status;
        EXPECT_CALL(mock_dispatcher, dispatch_call_result(_)).WillOnce([&status](const json& call_result) {
            status = call_result.at(ocpp::CALLRESULT_PAYLOAD).at("status");
        });
        display_message.handle_message(enhanced_message);
        return status;
    }
};

TEST_P(DisplayMessageLanguageTest, SupportedOrNoLanguageIsAccepted) {
    EXPECT_EQ(set_message(content("de")), "Accepted");
    EXPECT_EQ(set_message(content(std::nullopt)), "Accepted");
    EXPECT_EQ(displayed, 2);
}

// O01.FR.18: OCPP 2.0.1 has no status for an unsupported language
TEST_P(DisplayMessageLanguageTest, UnsupportedLanguageIsNotSupportedInOcpp21) {
    const bool is_ocpp21 = GetParam() == ocpp::OcppProtocolVersion::v21;
    EXPECT_EQ(set_message(content("xx")), is_ocpp21 ? "LanguageNotSupported" : "Accepted");
    EXPECT_EQ(displayed, is_ocpp21 ? 0 : 1);
}

TEST_P(DisplayMessageLanguageTest, UnsupportedLanguageOfMessageExtraIsNotSupportedInOcpp21) {
    const bool is_ocpp21 = GetParam() == ocpp::OcppProtocolVersion::v21;
    EXPECT_EQ(set_message(content("en_US"), std::vector<MessageContent>{content("nl"), content("xx")}),
              is_ocpp21 ? "LanguageNotSupported" : "Accepted");
}

INSTANTIATE_TEST_SUITE_P(Versions, DisplayMessageLanguageTest,
                         ::testing::Values(ocpp::OcppProtocolVersion::v201, ocpp::OcppProtocolVersion::v21));

} // namespace
