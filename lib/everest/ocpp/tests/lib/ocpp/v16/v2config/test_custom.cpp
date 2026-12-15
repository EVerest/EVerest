// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gtest/gtest.h>
#include <optional>

#include "configuration_stub.hpp"

namespace {
using namespace ocpp::v16::stubs;

ocpp::v2::Ocpp16KeyMappings create_custom_mappings(
    std::initializer_list<std::pair<const std::string, std::pair<std::string, std::string>>> entries) {
    ocpp::v2::Ocpp16KeyMappings mappings;
    for (const auto& [key, target] : entries) {
        const auto& [component, variable] = target;
        mappings.emplace(key, std::make_pair(ocpp::v2::Component{component}, ocpp::v2::Variable{variable}));
    }
    return mappings;
}

// expected values extracted from the JSON configuration files
// also see memory_storage.cpp
const std::map<std::string, std::string> expected_key_value = {
    {"AuthorizeConnectorZeroOnConnectorOne", "true"},
    {"BootNotificationAfterNetworkProfileSwitch", "true"},
    {"CentralSystemURI", "127.0.0.1:8180/steve/websocket/CentralSystemService/"},
    {"ChargeBoxSerialNumber", "cp001"},
    {"ChargePointId", "cp001"},
    {"ChargePointModel", "Yeti"},
    {"ChargePointVendor", "Pionix"},
    {"CompositeScheduleDefaultLimitAmps", "48"},
    {"CompositeScheduleDefaultLimitWatts", "33120"},
    {"CompositeScheduleDefaultNumberPhases", "3"},
    {"FirmwareVersion", "0.1"},
    {"LogMessages", "true"},
    {"LogMessagesFormat", ""},
    {"LogMessagesRaw", "false"},
    {"MaxCompositeScheduleDuration", "31536000"},
    {"MaxMessageSize", "65000"},
    {"MaxIncomingMessageSize", "4194304"},
    {"OcspRequestInterval", "604800"},
    {"ReportSuspendedEVSEReasonChange", "false"},
    {"RetryBackoffRandomRange", "10"},
    {"RetryBackoffRepeatTimes", "3"},
    {"RetryBackoffWaitMinimum", "3"},
    {"StopTransactionIfUnlockNotSupported", "false"},
    {"SupplyVoltage", "230"},
    {"SupportedChargingProfilePurposeTypes", "ChargePointMaxProfile,TxDefaultProfile,TxProfile"},
    {"SupportedCiphers12",
     "ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-ECDSA-AES256-GCM-SHA384:AES128-GCM-SHA256:AES256-GCM-SHA384"},
    {"SupportedCiphers13", "TLS_AES_256_GCM_SHA384:TLS_AES_128_GCM_SHA256"},
    {"SupportedMeasurands", "Energy.Active.Import.Register,Energy.Active.Export.Register,Power.Active.Import,Voltage,"
                            "Current.Import,Frequency,Current.Offered,Power.Offered,SoC,Temperature"},
    {"UnlockOnEVSideDisconnectWhenOffline", "false"},
    {"UseSslDefaultVerifyPaths", "true"},
    {"VerifyCsmsAllowWildcards", "false"},
    {"VerifyCsmsCommonName", "true"},
    {"WaitForStopTransactionsOnResetTimeout", "60"},
    {"WebsocketPingPayload", "hello there"},
    {"WebsocketPongTimeout", "5"},
    {"AuthorizeRemoteTxRequests", "false"},
    {"ClockAlignedDataInterval", "900"},
    {"ConnectionTimeOut", "10"},
    {"ConnectorPhaseRotation", "0.RST,1.RST"},
    {"GetConfigurationMaxKeys", "100"},
    {"HeartbeatInterval", "86400"},
    {"LocalAuthorizeOffline", "false"},
    {"LocalPreAuthorize", "false"},
    {"MeterValueSampleInterval", "0"},
    {"MeterValuesAlignedData", "Energy.Active.Import.Register"},
    {"MeterValuesSampledData", "Energy.Active.Import.Register"},
    {"NumberOfConnectors", "1"},
    {"ResetRetries", "1"},
    {"StopTransactionOnEVSideDisconnect", "true"},
    {"StopTransactionOnInvalidId", "true"},
    {"StopTxnAlignedData", "Energy.Active.Import.Register"},
    {"StopTxnSampledData", "Energy.Active.Import.Register"},
    {"SupportedFeatureProfiles",
     "Core,FirmwareManagement,RemoteTrigger,Reservation,LocalAuthListManagement,SmartCharging"},
    {"TransactionMessageAttempts", "1"},
    {"TransactionMessageRetryInterval", "10"},
    {"UnlockConnectorOnEVSideDisconnect", "true"},
    {"CustomDisplayCostAndPrice", "false"},
    {"SupportedFileTransferProtocols", "FTP"},
    {"LocalAuthListEnabled", "true"},
    {"LocalAuthListMaxLength", "42"},
    {"SendLocalListMaxLength", "42"},
    {"ChargeProfileMaxStackLevel", "42"},
    {"ChargingScheduleAllowedChargingRateUnit", "Current"},
    {"ChargingScheduleMaxPeriods", "42"},
    {"MaxChargingProfilesInstalled", "42"},
    {"DisableSecurityEventNotifications", "false"},
    {"SecurityProfile", "0"},
    {"ContractValidationOffline", "true"},
    {"ISO15118CertificateManagementEnabled", "true"},
    {"ISO15118PnCEnabled", "true"},
    {"UseTPM", "false"},
    {"UseTPMSeccLeafCertificate", "false"},
    {"LogRotationMaximumFileCount", "0"},
    {"LogRotationMaximumFileSize", "0"},
    {"TLSKeylogFile", "/tmp/ocpp_tls_keylog.txt"},
    {"LogRotation", "false"},
    {"LogRotationDateSuffix", "false"},
    {"EnableTLSKeylog", "false"},
};

TEST_P(Configuration, CustomKey) {
    using ConfigurationStatus = ocpp::v16::ConfigurationStatus;
    ASSERT_NE(get(), nullptr);

    const std::string key{"GTCustom"};
    const std::string value{"GTCustomValue"};

    EXPECT_FALSE(get()->get(key).has_value());
    EXPECT_EQ(get()->set(key, value), std::nullopt);

    // Generic set/get API treats unmapped custom keys as unknown keys.
}

TEST_P(Configuration, Get) {
    using ConfigurationStatus = ocpp::v16::ConfigurationStatus;
    ASSERT_NE(get(), nullptr);

    // non-existent key
    EXPECT_FALSE(get()->get("DoesNotExist").has_value());

    // read-only key
    auto kv = get()->get("ChargePointModel");
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().key, "ChargePointModel");
    EXPECT_EQ(kv.value().value, "Yeti");
    EXPECT_TRUE(kv.value().readonly);

    // read-write key

    kv = get()->get("ClockAlignedDataInterval");
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().key, "ClockAlignedDataInterval");
    EXPECT_EQ(kv.value().value, "900");
    EXPECT_FALSE(kv.value().readonly);

    // check key exists and has a value
    EXPECT_EQ(get()->getTLSKeylogFile(), "/tmp/ocpp_tls_keylog.txt");

    // check it is available via this call (read-only)
    kv = get()->get("TLSKeylogFile");
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().key, "TLSKeylogFile");
    EXPECT_EQ(kv.value().value, "/tmp/ocpp_tls_keylog.txt");
    EXPECT_TRUE(kv.value().readonly);

    // custom key (none defined)
}

TEST_P(Configuration, Set) {
    using ConfigurationStatus = ocpp::v16::ConfigurationStatus;
    ASSERT_NE(get(), nullptr);

    // non-existent key
    EXPECT_FALSE(get()->get("DoesNotExist").has_value());
    EXPECT_EQ(get()->set("DoesNotExist", "ToThisValue"), std::nullopt);

    // read-only key
    auto kv = get()->get("ChargePointModel");
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().key, "ChargePointModel");
    EXPECT_EQ(kv.value().value, "Yeti");
    EXPECT_TRUE(kv.value().readonly);

    // ReadOnly binds the CSMS only: the device model backend writes it for local callers
    const bool writes_read_only = GetParam() == "sql";
    const auto read_only_result =
        writes_read_only ? std::optional<ConfigurationStatus>{ConfigurationStatus::Accepted} : std::nullopt;
    EXPECT_EQ(get()->set("ChargePointModel", "ToThisValue"), read_only_result);
    kv = get()->get("ChargePointModel");
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().key, "ChargePointModel");
    EXPECT_EQ(kv.value().value, writes_read_only ? "ToThisValue" : "Yeti");
    EXPECT_TRUE(kv.value().readonly);

    // some other examples
    EXPECT_EQ(get()->set("ChargePointSerialNumber", "SN-1"), read_only_result);
    EXPECT_EQ(get()->set("ICCID", "ICCID-1"), read_only_result);
    EXPECT_EQ(get()->set("ConnectorPhaseRotationMaxLength", "3"), read_only_result);
    EXPECT_EQ(get()->set("MeterType", "Meter-1"), read_only_result);
    EXPECT_EQ(get()->set("UseSslDefaultVerifyPaths", "false"), read_only_result);
    // derived by the stack
    EXPECT_EQ(get()->set("CertificateStoreMaxLength", "10"), std::nullopt);
    EXPECT_EQ(get()->set("NumberOfConnectors", "5"), std::nullopt);

    // read-write key
    kv = get()->get("ClockAlignedDataInterval");
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().key, "ClockAlignedDataInterval");
    EXPECT_EQ(kv.value().value, "900");
    EXPECT_FALSE(kv.value().readonly);

    EXPECT_EQ(get()->set("ClockAlignedDataInterval", "1201"), ConfigurationStatus::Accepted);
    kv = get()->get("ClockAlignedDataInterval");
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().key, "ClockAlignedDataInterval");
    EXPECT_EQ(kv.value().value, "1201");
    EXPECT_FALSE(kv.value().readonly);

    // read-only key

    // check key exists and has a value
    EXPECT_EQ(get()->getTLSKeylogFile(), "/tmp/ocpp_tls_keylog.txt");
    kv = get()->get("TLSKeylogFile");
    ASSERT_TRUE(kv);
    EXPECT_TRUE(kv.value().readonly);
    if (GetParam() == "sql") {
        EXPECT_EQ(get()->set("TLSKeylogFile", "/tmp/other_keylog.txt"), ConfigurationStatus::Accepted);
        EXPECT_EQ(get()->getTLSKeylogFile(), "/tmp/other_keylog.txt");
    } else {
        EXPECT_EQ(get()->set("TLSKeylogFile", "1201"), std::nullopt);
        EXPECT_EQ(get()->getTLSKeylogFile(), "/tmp/ocpp_tls_keylog.txt");
    }

    // custom key (none defined)
}

TEST_P(Configuration, SetGetReportSuspendedEVSEReasonChange) {
    using ConfigurationStatus = ocpp::v16::ConfigurationStatus;
    ASSERT_NE(get(), nullptr);

    auto kv = get()->get("ReportSuspendedEVSEReasonChange");
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().key, "ReportSuspendedEVSEReasonChange");
    EXPECT_EQ(kv.value().value, "false");
    EXPECT_FALSE(kv.value().readonly);

    EXPECT_EQ(get()->set("ReportSuspendedEVSEReasonChange", "true"), ConfigurationStatus::Accepted);
    kv = get()->get("ReportSuspendedEVSEReasonChange");
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().key, "ReportSuspendedEVSEReasonChange");
    EXPECT_EQ(kv.value().value, "true");
    EXPECT_FALSE(kv.value().readonly);

    EXPECT_EQ(get()->set("ReportSuspendedEVSEReasonChange", "NotABool"), ConfigurationStatus::Rejected);
    kv = get()->get("ReportSuspendedEVSEReasonChange");
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().value, "true");

    // restore the default, the JSON backend persists to the user config
    EXPECT_EQ(get()->set("ReportSuspendedEVSEReasonChange", "false"), ConfigurationStatus::Accepted);
    kv = get()->get("ReportSuspendedEVSEReasonChange");
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().value, "false");
}

TEST_P(Configuration, SetGetBootNotificationAfterNetworkProfileSwitch) {
    using ConfigurationStatus = ocpp::v16::ConfigurationStatus;
    ASSERT_NE(get(), nullptr);

    EXPECT_EQ(get()->getBootNotificationAfterNetworkProfileSwitch(), true);
    auto kv = get()->get("BootNotificationAfterNetworkProfileSwitch");
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().value, "true");
    EXPECT_FALSE(kv.value().readonly);

    EXPECT_EQ(get()->set("BootNotificationAfterNetworkProfileSwitch", "false"), ConfigurationStatus::Accepted);
    EXPECT_EQ(get()->getBootNotificationAfterNetworkProfileSwitch(), false);

    EXPECT_EQ(get()->set("BootNotificationAfterNetworkProfileSwitch", "NotABool"), ConfigurationStatus::Rejected);
    EXPECT_EQ(get()->getBootNotificationAfterNetworkProfileSwitch(), false);

    // restore the default, the JSON backend persists to the user config
    get()->setBootNotificationAfterNetworkProfileSwitch(true);
    EXPECT_EQ(get()->getBootNotificationAfterNetworkProfileSwitch(), true);
}

TEST_P(Configuration, SetGetUnlockOnEVSideDisconnectWhenOffline) {
    using ConfigurationStatus = ocpp::v16::ConfigurationStatus;
    ASSERT_NE(get(), nullptr);

    EXPECT_EQ(get()->getUnlockOnEVSideDisconnectWhenOffline(), false);
    auto kv = get()->get("UnlockOnEVSideDisconnectWhenOffline");
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().value, "false");
    EXPECT_FALSE(kv.value().readonly);

    EXPECT_EQ(get()->set("UnlockOnEVSideDisconnectWhenOffline", "true"), ConfigurationStatus::Accepted);
    EXPECT_EQ(get()->getUnlockOnEVSideDisconnectWhenOffline(), true);

    EXPECT_EQ(get()->set("UnlockOnEVSideDisconnectWhenOffline", "NotABool"), ConfigurationStatus::Rejected);
    EXPECT_EQ(get()->getUnlockOnEVSideDisconnectWhenOffline(), true);

    // restore the default, the JSON backend persists to the user config
    get()->setUnlockOnEVSideDisconnectWhenOffline(false);
    EXPECT_EQ(get()->getUnlockOnEVSideDisconnectWhenOffline(), false);
}

TEST_P(Configuration, GetAllKeyValue) {
    ASSERT_NE(get(), nullptr);

    const auto values = get()->get_all_key_value();
    EXPECT_EQ(values.size(), expected_key_value.size());

    std::map<std::string, std::string> not_found;
    std::map<std::string, std::string> missing = expected_key_value;

    for (const auto& i : values) {
        // std::cout << "Looking for: " << i << '\n';
        if (const auto& search = expected_key_value.find(i.key); search == expected_key_value.end()) {
            not_found.insert({i.key, i.value.value_or("")});
        } else {
            missing.erase(i.key);
            std::string actual{i.value.value_or("")};
            SCOPED_TRACE("Name: " + std::string{i.key});
            EXPECT_EQ(search->second, actual);
        }
    }

    EXPECT_TRUE(not_found.empty());
    if (!not_found.empty()) {
        std::cout << "Not found:\n";
        for (const auto& i : not_found) {
            std::cout << "{\"" << i.first << "\",\"" << i.second << "\"},\n";
        }
    }

    EXPECT_TRUE(missing.empty());
    if (!missing.empty()) {
        std::cout << "Missing:\n";
        for (const auto& i : missing) {
            std::cout << "{\"" << i.first << "\",\"" << i.second << "\"},\n";
        }
    }
}

// -----------------------------------------------------------------------------
// Oneoff tests where there are differences between implementations
// Note: TEST_F and not TEST_P

TEST_F(Configuration, setCustomKeyV2) {
    using ConfigurationStatus = ocpp::v16::ConfigurationStatus;
    ASSERT_TRUE(device_model);

    const std::string key{"GTCustom"};
    const std::string value{"GTCustomValue"};
    // a mapping target must exist when the configuration is created
    device_model->set("SomeOtherCtrlr", "GTCustomVar", "");
    createV2Config(create_custom_mappings({{key, {"SomeOtherCtrlr", "GTCustomVar"}}}));

    EXPECT_TRUE(v2_config->get(key).has_value());
    auto kv = v2_config->get(key);
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().key, key.c_str());
    EXPECT_EQ(kv.value().value, "");
    EXPECT_FALSE(kv.value().readonly);

    EXPECT_EQ(v2_config->set(key, value), ConfigurationStatus::Accepted);
    kv = v2_config->get(key);
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().key, key.c_str());
    EXPECT_EQ(kv.value().value, value.c_str());
    EXPECT_FALSE(kv.value().readonly);

    // TODO: test that force=true allows update of a read-only key
    // and force=false rejects update.
}

TEST_F(Configuration, SetV2) {
    using ConfigurationStatus = ocpp::v16::ConfigurationStatus;
    ASSERT_TRUE(device_model);
    // a mapping target must exist when the configuration is created
    device_model->set("SomeOtherCtrlr", "ACustomKeyVar", "");
    device_model->set("SomeOtherCtrlr", "ACustomRWKeyVar", "");
    device_model->set_readonly("ACustomKeyVar");
    createV2Config(create_custom_mappings({{"ACustomKey", {"SomeOtherCtrlr", "ACustomKeyVar"}},
                                           {"ACustomRWKey", {"SomeOtherCtrlr", "ACustomRWKeyVar"}}}));

    // non-existent key
    EXPECT_FALSE(v2_config->get("DoesNotExist").has_value());
    EXPECT_EQ(v2_config->set("DoesNotExist", "ToThisValue"), std::nullopt);

    // read-only key
    auto kv = v2_config->get("ChargePointModel");
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().key, "ChargePointModel");
    EXPECT_EQ(kv.value().value, "Yeti");
    EXPECT_TRUE(kv.value().readonly);

    EXPECT_EQ(v2_config->set("ChargePointModel", "ToThisValue"), ConfigurationStatus::Accepted);
    kv = v2_config->get("ChargePointModel");
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().key, "ChargePointModel");
    EXPECT_EQ(kv.value().value, "ToThisValue");
    EXPECT_TRUE(kv.value().readonly);

    // read-write key
    kv = v2_config->get("ClockAlignedDataInterval");
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().key, "ClockAlignedDataInterval");
    EXPECT_EQ(kv.value().value, "900");
    EXPECT_FALSE(kv.value().readonly);

    EXPECT_EQ(v2_config->set("ClockAlignedDataInterval", "1201"), ConfigurationStatus::Accepted);
    kv = v2_config->get("ClockAlignedDataInterval");
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().key, "ClockAlignedDataInterval");
    EXPECT_EQ(kv.value().value, "1201");
    EXPECT_FALSE(kv.value().readonly);

    // read-only key

    // check key exists and has a value
    EXPECT_EQ(v2_config->getTLSKeylogFile(), "/tmp/ocpp_tls_keylog.txt");
    kv = v2_config->get("TLSKeylogFile");
    ASSERT_TRUE(kv);
    EXPECT_TRUE(kv.value().readonly);
    EXPECT_EQ(v2_config->set("TLSKeylogFile", "/tmp/other_keylog.txt"), ConfigurationStatus::Accepted);
    EXPECT_EQ(v2_config->getTLSKeylogFile(), "/tmp/other_keylog.txt");

    // custom key (read only)
    kv = v2_config->get("ACustomKey");
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().key, "ACustomKey");
    EXPECT_EQ(kv.value().value, "");
    EXPECT_TRUE(kv.value().readonly);
    EXPECT_EQ(v2_config->set("ACustomKey", "ToThisValueToo"), ConfigurationStatus::Accepted);
    kv = v2_config->get("ACustomKey");
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().key, "ACustomKey");
    EXPECT_EQ(kv.value().value, "ToThisValueToo");
    EXPECT_TRUE(kv.value().readonly);

    // custom key (read write)
    kv = v2_config->get("ACustomRWKey");
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().key, "ACustomRWKey");
    EXPECT_EQ(kv.value().value, "");
    EXPECT_FALSE(kv.value().readonly);
    EXPECT_EQ(v2_config->set("ACustomRWKey", "ToThisValueTooMore"), ConfigurationStatus::Accepted);
    kv = v2_config->get("ACustomRWKey");
    ASSERT_TRUE(kv);
    EXPECT_EQ(kv.value().key, "ACustomRWKey");
    EXPECT_EQ(kv.value().value, "ToThisValueTooMore");
    EXPECT_FALSE(kv.value().readonly);
}

TEST_F(Configuration, SetV2RejectsStackDerivedKeys) {
    ASSERT_TRUE(device_model);
    for (const auto* key : {"CentralSystemURI", "ChargePointId", "ChargingScheduleAllowedChargingRateUnit", "HostName",
                            "LocalAuthListMaxLength", "CertificateStoreMaxLength", "NumberOfConnectors",
                            "SupportedFeatureProfiles", "SupportedMeasurands"}) {
        const auto before = v2_config->get(key);
        EXPECT_EQ(v2_config->set(key, "ToThisValue"), std::nullopt) << key;
        const auto after = v2_config->get(key);
        ASSERT_EQ(before.has_value(), after.has_value()) << key;
        if (before.has_value()) {
            EXPECT_EQ(before->value, after->value) << key;
        }
    }
}

} // namespace
