// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "stubs/v2_chargepoint_stub.hpp"

#include <ModuleAdapterStub.hpp>
#include <v16_chargepoint.hpp>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <everest/ocpp_module_common/device_model/external_owners.hpp>
#include <everest/ocpp_module_common/error_mapping.hpp>

namespace {
using namespace ocpp_multi;

std::string get_simplified_error_type(const std::string& error_type) {
    // this function should return everything after the first '/'
    // delimiter - if there is no delimiter or the delimiter is at
    // the end, it should return the input itself
    static constexpr auto TYPE_INTERFACE_DELIMITER = '/';

    auto input = std::istringstream(error_type);
    std::string tmp;

    // move right after the first delimiter
    std::getline(input, tmp, TYPE_INTERFACE_DELIMITER);

    if (!input) {
        // no delimiter found or delimiter at the end
        return error_type;
    }

    // get the rest of the input
    std::getline(input, tmp);

    return tmp;
};

std::string vendor_error_code_orig(const Everest::error::Error& error) {
    return get_simplified_error_type(error.type) + '/' + error.sub_type;
}

namespace fs = std::filesystem;

class ChargePointV16Tester : public ChargePointV16 {
public:
    using ChargePointV16::cb_reset;
    using ChargePointV16::ChargePointV16;
};

// ChargePointV16 on a real OCPP 1.6 stack backed by the device model; never started or connected
/// \brief Accepts every write and records the results
class OwnerConnection : public ocpp_module_common::device_model::DeviceModelOwnerConnection {
public:
    std::string module_id() const override {
        return "device_model_api";
    }
    void set_registration_result(const types::ocpp_device_model::RegistrationResult& result) override {
        this->results.push_back(result);
    }
    types::ocpp::SetVariableStatusEnumType set_value(const types::ocpp_device_model::WriteRequest& request,
                                                     const std::string& request_id) override {
        // Published before the answer, as the module providing the interface does
        if (this->owners != nullptr) {
            types::ocpp_device_model::OwnerMessage message;
            message.write_result = types::ocpp_device_model::WriteResult{
                request_id, request, types::ocpp::SetVariableStatusEnumType::Accepted};
            this->owners->on_owner_message(0, message);
        }
        return types::ocpp::SetVariableStatusEnumType::Accepted;
    }
    ocpp_module_common::device_model::ExternalOwners* owners{nullptr};
    std::vector<types::ocpp_device_model::RegistrationResult> results;
};

class ChargePointV16ConfigurationTest : public testing::Test {
protected:
    std::shared_ptr<OwnerConnection> m_owner_connection{std::make_shared<OwnerConnection>()};
    ocpp_module_common::device_model::ExternalOwners m_external_owners{{m_owner_connection}};
    module::stub::QuietModuleAdapterStub m_adapter;
    Requirement m_requirement{"ocpp", 0};
    evse_securityIntf m_security{&m_adapter, m_requirement, "security", std::nullopt};
    testing::NiceMock<stubs::GenericChargePointCallbacksMock> m_callbacks;
    ChargePointV16Tester m_chargepoint{m_callbacks, m_security};
    fs::path m_work_dir;

    virtual fs::path message_log_path() const {
        return m_work_dir / "logs";
    }

    void SetUp() override {
        m_work_dir = fs::temp_directory_path() / "ocppmulti_v16_chargepoint_tests" /
                     testing::UnitTest::GetInstance()->current_test_info()->name();
        fs::remove_all(m_work_dir);
        fs::create_directories(m_work_dir / "share");
        fs::create_directory_symlink(fs::absolute(LIBOCPP_V16_CONFIG_DIR), m_work_dir / "share" / "OCPP");

        GenericChargePointInterface::init_args_t args;
        args.message_log_path = message_log_path();
        args.share_path = m_work_dir / "share";
        args.v16_database_path = m_work_dir;
        args.v2_device_model_config_path = fs::absolute(LIBOCPP_COMPONENT_CONFIG_DIR);
        args.v2_device_model_database_migration_path = fs::absolute(LIBOCPP_DEVICE_MODEL_MIGRATIONS_DIR);
        args.v2_device_model_database_path = m_work_dir / "device_model_storage.db";
        // the shipped custom component configs define two EVSEs
        args.evse_connector_structure = {{1, 1}, {2, 1}};
        args.connector_mapping = {{1, {{1, 1}}}, {2, {{1, 2}}}};
        args.v16_ocpp16_network_config_slot = 1;
        args.v16_enable_legacy_config_migration = false;
        m_owner_connection->owners = &m_external_owners;
        m_external_owners.set_startup_registrations(0, {});
        args.external_owners = &m_external_owners;
        m_chargepoint.init(args);
    }

    void TearDown() override {
        m_external_owners.detach();
        fs::remove_all(m_work_dir);
    }

    ocpp::v2::SetVariableResult set_variable(const std::string& component, const std::string& variable,
                                             const std::string& value,
                                             const std::optional<std::string>& instance = std::nullopt) {
        ocpp::v2::SetVariableData data;
        data.component.name = component;
        if (instance.has_value()) {
            data.component.instance = instance.value();
        }
        data.variable.name = variable;
        data.attributeValue = value;
        const auto outcomes = m_chargepoint.set_variables({data}, "test");
        EXPECT_EQ(outcomes.size(), 1u);
        return outcomes.empty() ? ocpp::v2::SetVariableResult{} : outcomes.front().result;
    }

    std::optional<std::string> get_variable(const std::string& component, const std::string& variable,
                                            const std::optional<std::string>& instance = std::nullopt) {
        ocpp::v2::GetVariableData data;
        data.component.name = component;
        if (instance.has_value()) {
            data.component.instance = instance.value();
        }
        data.variable.name = variable;
        const auto values = m_chargepoint.get_variables({data});
        if (values.size() != 1 || !values.front().attributeValue.has_value()) {
            return std::nullopt;
        }
        return values.front().attributeValue->get();
    }
};

class ChargePointV16LoggingTest : public ChargePointV16ConfigurationTest, public testing::WithParamInterface<bool> {
protected:
    fs::path message_log_path() const override {
        if (GetParam()) {
            std::ofstream(m_work_dir / "parent") << "Blocks directory creation";
        }
        return m_work_dir / "parent" / "nested" / "logs";
    }
};

TEST_P(ChargePointV16LoggingTest, initializesWithMissingLogDirectory) {
    if (!GetParam()) {
        EXPECT_TRUE(fs::is_directory(m_work_dir / "parent" / "nested" / "logs"));
    }
}

INSTANTIATE_TEST_SUITE_P(MessageLogPath, ChargePointV16LoggingTest, testing::Bool());

TEST(ChargePointV16, defaultIsFault) {
    Everest::error::Error error;
    EXPECT_FALSE(ocpp_module_common::DefaultErrorMappingV16::is_fault(error));
}

TEST(ChargePointV16, defaultVendorErrorCode) {
    Everest::error::Error error;
    error.type = "";
    EXPECT_EQ(ocpp_module_common::DefaultErrorMappingV16::vendor_error_code(error), "/");
    error.sub_type = "12345";
    EXPECT_EQ(ocpp_module_common::DefaultErrorMappingV16::vendor_error_code(error), "/12345");
    error.type = "/";
    EXPECT_EQ(ocpp_module_common::DefaultErrorMappingV16::vendor_error_code(error), "/12345");
    error.type = "abcd/";
    EXPECT_EQ(ocpp_module_common::DefaultErrorMappingV16::vendor_error_code(error), "/12345");
    error.type = "abcd/def";
    EXPECT_EQ(ocpp_module_common::DefaultErrorMappingV16::vendor_error_code(error), "def/12345");
    error.sub_type = "";
    EXPECT_EQ(ocpp_module_common::DefaultErrorMappingV16::vendor_error_code(error), "def/");
    error.type = "abcd/def/ghi";
    error.sub_type = "apples";
    EXPECT_EQ(ocpp_module_common::DefaultErrorMappingV16::vendor_error_code(error), "def/ghi/apples");
}

TEST(ChargePointV16, defaultVendorErrorCodeOriginal) {
    Everest::error::Error error;
    error.type = "";
    EXPECT_EQ(vendor_error_code_orig(error), "/");
    error.sub_type = "12345";
    EXPECT_EQ(vendor_error_code_orig(error), "/12345");
    error.type = "/";
    EXPECT_EQ(vendor_error_code_orig(error), "/12345");
    error.type = "abcd/";
    EXPECT_EQ(vendor_error_code_orig(error), "/12345");
    error.type = "abcd/def";
    EXPECT_EQ(vendor_error_code_orig(error), "def/12345");
    error.sub_type = "";
    EXPECT_EQ(vendor_error_code_orig(error), "def/");
    error.type = "abcd/def/ghi";
    error.sub_type = "apples";
    EXPECT_EQ(ocpp_module_common::DefaultErrorMappingV16::vendor_error_code(error), "def/ghi/apples");
}

TEST(ChargePointV16, encodePauseReasonsEmpty) {
    EXPECT_EQ(ChargePointV16::encode_pause_reasons(std::nullopt), std::nullopt);

    types::evse_manager::ChargingPausedEVSEReasons reasons;
    EXPECT_TRUE(reasons.reasons.empty());
    EXPECT_EQ(ChargePointV16::encode_pause_reasons(reasons), std::nullopt);
}

TEST(ChargePointV16, encodePauseReasonsSingle) {
    types::evse_manager::ChargingPausedEVSEReasons reasons;

    reasons.reasons = {types::evse_manager::PauseChargingEVSEReasonEnum::NoEnergy};
    auto encoded = ChargePointV16::encode_pause_reasons(reasons);
    ASSERT_TRUE(encoded.has_value());
    EXPECT_EQ(static_cast<std::string>(encoded.value()), "NoEnergy");

    reasons.reasons = {types::evse_manager::PauseChargingEVSEReasonEnum::Error};
    encoded = ChargePointV16::encode_pause_reasons(reasons);
    ASSERT_TRUE(encoded.has_value());
    EXPECT_EQ(static_cast<std::string>(encoded.value()), "Error");

    reasons.reasons = {types::evse_manager::PauseChargingEVSEReasonEnum::UserPause};
    encoded = ChargePointV16::encode_pause_reasons(reasons);
    ASSERT_TRUE(encoded.has_value());
    EXPECT_EQ(static_cast<std::string>(encoded.value()), "UserPause");
}

TEST(ChargePointV16, encodePauseReasonsDeduplicates) {
    types::evse_manager::ChargingPausedEVSEReasons reasons;
    reasons.reasons = {types::evse_manager::PauseChargingEVSEReasonEnum::UserPause,
                       types::evse_manager::PauseChargingEVSEReasonEnum::UserPause,
                       types::evse_manager::PauseChargingEVSEReasonEnum::Error};
    const auto encoded = ChargePointV16::encode_pause_reasons(reasons);
    ASSERT_TRUE(encoded.has_value());
    EXPECT_EQ(static_cast<std::string>(encoded.value()), "Error,UserPause");
}

TEST(ChargePointV16, encodePauseReasonsSortedAlphabetically) {
    types::evse_manager::ChargingPausedEVSEReasons reasons;

    reasons.reasons = {types::evse_manager::PauseChargingEVSEReasonEnum::Error,
                       types::evse_manager::PauseChargingEVSEReasonEnum::NoEnergy,
                       types::evse_manager::PauseChargingEVSEReasonEnum::UserPause};
    const auto encoded = ChargePointV16::encode_pause_reasons(reasons);
    ASSERT_TRUE(encoded.has_value());
    EXPECT_EQ(static_cast<std::string>(encoded.value()), "Error,NoEnergy,UserPause");

    reasons.reasons = {types::evse_manager::PauseChargingEVSEReasonEnum::UserPause,
                       types::evse_manager::PauseChargingEVSEReasonEnum::NoEnergy,
                       types::evse_manager::PauseChargingEVSEReasonEnum::Error};
    const auto reversed = ChargePointV16::encode_pause_reasons(reasons);
    ASSERT_TRUE(reversed.has_value());
    EXPECT_EQ(static_cast<std::string>(reversed.value()), "Error,NoEnergy,UserPause");
}

TEST(ChargePointV16, encodePauseReasonsFitsCiString) {
    types::evse_manager::ChargingPausedEVSEReasons reasons;
    reasons.reasons = {types::evse_manager::PauseChargingEVSEReasonEnum::UserPause,
                       types::evse_manager::PauseChargingEVSEReasonEnum::Error,
                       types::evse_manager::PauseChargingEVSEReasonEnum::NoEnergy};
    const auto encoded = ChargePointV16::encode_pause_reasons(reasons);
    ASSERT_TRUE(encoded.has_value());
    EXPECT_EQ(static_cast<std::string>(encoded.value()).size(), 24u);
    EXPECT_EQ(static_cast<std::string>(encoded.value()), "Error,NoEnergy,UserPause");
}

TEST_F(ChargePointV16ConfigurationTest, monitoredKeyChangeStillReachesVariableSet) {
    std::optional<std::string> monitored_value;
    m_chargepoint.register_variable_listener({"ISO15118Ctrlr"}, {"PnCEnabled"},
                                             [&monitored_value](const ocpp::v2::Component&, const ocpp::v2::Variable&,
                                                                const std::string& value) { monitored_value = value; });

    EXPECT_CALL(m_callbacks, cb_variable_set(testing::Truly([](const ocpp::v2::SetVariableData& data) {
                    return data.component.name.get() == "ISO15118Ctrlr" && data.variable.name.get() == "PnCEnabled" &&
                           data.attributeValue.get() == "false";
                })));

    const auto result = set_variable("ISO15118Ctrlr", "PnCEnabled", "false");
    ASSERT_EQ(result.attributeStatus, ocpp::v2::SetVariableStatusEnum::Accepted);
    EXPECT_EQ(monitored_value, "false");
}

TEST_F(ChargePointV16ConfigurationTest, unmonitoredKeyChangeStillReachesVariableSet) {
    EXPECT_CALL(m_callbacks, cb_variable_set(testing::Truly([](const ocpp::v2::SetVariableData& data) {
                    return data.component.name.get() == "ISO15118Ctrlr" && data.variable.name.get() == "PnCEnabled" &&
                           data.attributeValue.get() == "false";
                })))
        .Times(1);

    const auto result = set_variable("ISO15118Ctrlr", "PnCEnabled", "false");
    ASSERT_EQ(result.attributeStatus, ocpp::v2::SetVariableStatusEnum::Accepted);
}

TEST_F(ChargePointV16ConfigurationTest, monitoredVariableIsReportedOnce) {
    std::vector<std::string> reported;
    m_chargepoint.register_variable_listener({"ISO15118Ctrlr"}, {"PnCEnabled"},
                                             [&reported](const ocpp::v2::Component&, const ocpp::v2::Variable&,
                                                         const std::string& value) { reported.push_back(value); });

    ASSERT_EQ(set_variable("ISO15118Ctrlr", "PnCEnabled", "false").attributeStatus,
              ocpp::v2::SetVariableStatusEnum::Accepted);
    EXPECT_EQ(reported, std::vector<std::string>{"false"});
}

TEST_F(ChargePointV16ConfigurationTest, changeOfAnUnmonitoredKeyDoesNotReachTheListener) {
    std::vector<std::string> reported;
    m_chargepoint.register_variable_listener(
        {"ISO15118Ctrlr"}, {"PnCEnabled"},
        [&reported](const ocpp::v2::Component&, const ocpp::v2::Variable& variable, const std::string&) {
            reported.push_back(variable.name.get());
        });

    ASSERT_EQ(set_variable("TxCtrlr", "EVConnectionTimeOut", "45").attributeStatus,
              ocpp::v2::SetVariableStatusEnum::Accepted);
    EXPECT_TRUE(reported.empty());
}

// The key of an owner's variable may be mapped after the variable is monitored
TEST_F(ChargePointV16ConfigurationTest, monitoredVariableReportsChangesOfAKeyMappedLater) {
    std::optional<std::string> monitored_value;
    m_chargepoint.register_variable_listener({"CoolingUnit"}, {"FanSpeedLimit"},
                                             [&monitored_value](const ocpp::v2::Component&, const ocpp::v2::Variable&,
                                                                const std::string& value) { monitored_value = value; });

    types::ocpp_device_model::VariableAttribute attribute;
    attribute.value = "80";
    attribute.mutability = types::ocpp_device_model::MutabilityEnum::ReadWrite;
    types::ocpp_device_model::RegisteredVariable variable;
    variable.variable.name = "FanSpeedLimit";
    variable.characteristics.data_type = types::ocpp_device_model::DataEnum::integer;
    variable.characteristics.supports_monitoring = false;
    variable.attributes.push_back(attribute);
    variable.ocpp16_key = "CoolingFanSpeedLimit";
    types::ocpp_device_model::RegisteredComponent component;
    component.component.name = "CoolingUnit";
    component.variables.push_back(variable);
    types::ocpp_device_model::Registration registration;
    registration.owner = "cooling_unit";
    registration.components.push_back(component);
    m_external_owners.on_registration(0, registration);
    ASSERT_EQ(m_owner_connection->results.size(), 1u);
    ASSERT_TRUE(m_owner_connection->results.front().rejected.empty());

    const auto result = set_variable("", "CoolingFanSpeedLimit", "60");
    ASSERT_EQ(result.attributeStatus, ocpp::v2::SetVariableStatusEnum::Accepted);
    EXPECT_EQ(monitored_value, "60");
    EXPECT_EQ(get_variable("CoolingUnit", "FanSpeedLimit"), "60");
}

TEST_F(ChargePointV16ConfigurationTest, readOnlyKeyBackedVariableIsWritable) {
    std::optional<std::string> monitored_value;
    m_chargepoint.register_variable_listener({"InternalCtrlr"}, {"ChargePointModel"},
                                             [&monitored_value](const ocpp::v2::Component&, const ocpp::v2::Variable&,
                                                                const std::string& value) { monitored_value = value; });

    const auto result = set_variable("InternalCtrlr", "ChargePointModel", "Model-X");
    ASSERT_EQ(result.attributeStatus, ocpp::v2::SetVariableStatusEnum::Accepted);
    EXPECT_EQ(monitored_value, "Model-X");
    EXPECT_EQ(get_variable("InternalCtrlr", "ChargePointModel"), "Model-X");
}

TEST_F(ChargePointV16ConfigurationTest, stackDerivedReadOnlyKeyStaysRejected) {
    const auto result = set_variable("OCPP16LegacyCtrlr", "NumberOfConnectors", "5");
    EXPECT_EQ(result.attributeStatus, ocpp::v2::SetVariableStatusEnum::Rejected);
}

TEST_F(ChargePointV16ConfigurationTest, keyOnlyFormWritesReadOnlyKey) {
    const auto result = set_variable("", "ChargePointModel", "Model-Y");
    ASSERT_EQ(result.attributeStatus, ocpp::v2::SetVariableStatusEnum::Accepted);
    EXPECT_EQ(get_variable("", "ChargePointModel"), "Model-Y");
}

TEST_F(ChargePointV16ConfigurationTest, centralSystemUriIsChangedThroughNetworkConfiguration) {
    const std::string new_url = "ws://csms.example.com:9000/ocpp";
    const auto active_url = get_variable("NetworkConfiguration", "OcppCsmsUrl", "1");
    ASSERT_TRUE(active_url.has_value());
    ASSERT_NE(active_url, new_url);

    // the key would overwrite the active slot 1
    EXPECT_EQ(set_variable("", "CentralSystemURI", new_url).attributeStatus, ocpp::v2::SetVariableStatusEnum::Rejected);
    EXPECT_EQ(set_variable("NetworkConfiguration", "OcppCsmsUrl", new_url, "1").attributeStatus,
              ocpp::v2::SetVariableStatusEnum::Rejected);
    EXPECT_EQ(get_variable("NetworkConfiguration", "OcppCsmsUrl", "1"), active_url);

    // slot 2 is neither active nor in NetworkConfigurationPriority; 1.6 reports connection-config writes as
    // RebootRequired because it reads network profiles on (re)connect only
    EXPECT_EQ(set_variable("NetworkConfiguration", "OcppCsmsUrl", new_url, "2").attributeStatus,
              ocpp::v2::SetVariableStatusEnum::RebootRequired);
    EXPECT_EQ(get_variable("NetworkConfiguration", "OcppCsmsUrl", "2"), new_url);
}

TEST_F(ChargePointV16ConfigurationTest, evConnectionTimeoutIsReadFromConnectionTimeOutKey) {
    const auto result = set_variable("TxCtrlr", "EVConnectionTimeOut", "45");
    ASSERT_EQ(result.attributeStatus, ocpp::v2::SetVariableStatusEnum::Accepted);

    EXPECT_EQ(m_chargepoint.get_ev_connection_timeout(), 45);
}

TEST_F(ChargePointV16ConfigurationTest, resetKeepingTransactionsPassesTheWaitForStopTransactionsTimeout) {
    ASSERT_EQ(set_variable("InternalCtrlr", "ResumeTransactionsOnReset", "true").attributeStatus,
              ocpp::v2::SetVariableStatusEnum::Accepted);
    ASSERT_EQ(set_variable("OCPP16LegacyCtrlr", "WaitForStopTransactionsOnResetTimeout", "45").attributeStatus,
              ocpp::v2::SetVariableStatusEnum::Accepted);

    std::optional<GenericChargePointCallbacks::TransactionResumption> resumption;
    EXPECT_CALL(m_callbacks,
                cb_reset(testing::Eq(std::nullopt), GenericChargePointCallbacks::ResetType::Hard, testing::_))
        .WillOnce(testing::SaveArg<2>(&resumption));
    m_chargepoint.cb_reset(ocpp::v16::ResetType::Hard);

    ASSERT_TRUE(resumption.has_value());
    EXPECT_TRUE(resumption->allow_energy_transfer);
    EXPECT_EQ(resumption->report_timeout, std::chrono::seconds(45));
}

TEST_F(ChargePointV16ConfigurationTest, resetKeepsNoTransactionsByDefault) {
    EXPECT_CALL(m_callbacks, cb_reset(testing::Eq(std::nullopt), GenericChargePointCallbacks::ResetType::Soft,
                                      testing::Eq(std::nullopt)));
    m_chargepoint.cb_reset(ocpp::v16::ResetType::Soft);
}

} // namespace
