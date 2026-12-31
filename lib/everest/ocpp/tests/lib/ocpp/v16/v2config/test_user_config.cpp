// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

#include "configuration_stub.hpp"

namespace {
using namespace ocpp::v16::stubs;

TEST_P(Configuration, setChargepointInformation) {
    ASSERT_NE(get(), nullptr);
    // initial values are from the JSON unit test config files
    EXPECT_EQ(get()->getChargeBoxSerialNumber(), "cp001");
    EXPECT_EQ(get()->getChargePointSerialNumber(), std::nullopt);
    EXPECT_EQ(get()->getFirmwareVersion(), "0.1");

    EXPECT_EQ(get()->getChargePointVendor(), "Pionix");
    EXPECT_EQ(get()->getChargePointModel(), "Yeti");

    get()->setChargepointInformation("chargePointVendor", "chargePointModel", "chargePointSerialNumber",
                                     "chargeBoxSerialNumber", "firmwareVersion");
    EXPECT_EQ(get()->getChargePointVendor(), "chargePointVendor");
    EXPECT_EQ(get()->getChargePointModel(), "chargePointModel");
    EXPECT_EQ(get()->getChargePointSerialNumber(), "chargePointSerialNumber");
    EXPECT_EQ(get()->getChargeBoxSerialNumber(), "chargeBoxSerialNumber");
    EXPECT_EQ(get()->getFirmwareVersion(), "firmwareVersion");

    const auto charge_box_serial_number_kv = get()->getChargeBoxSerialNumberKeyValue();
    ASSERT_TRUE(charge_box_serial_number_kv.has_value());
    EXPECT_EQ(charge_box_serial_number_kv->key, "ChargeBoxSerialNumber");
    EXPECT_EQ(charge_box_serial_number_kv->value, "chargeBoxSerialNumber");
    EXPECT_TRUE(charge_box_serial_number_kv->readonly);

    auto kv = get()->getFirmwareVersionKeyValue();
    EXPECT_EQ(kv.key, "FirmwareVersion");
    EXPECT_EQ(kv.value, "firmwareVersion");
    EXPECT_TRUE(kv.readonly);
}

TEST_P(Configuration, setChargepointMeterInformation) {
    ASSERT_NE(get(), nullptr);
    // initial values are from the JSON unit test config files
    EXPECT_EQ(get()->getMeterSerialNumber(), std::nullopt);
    EXPECT_EQ(get()->getMeterType(), std::nullopt);

    get()->setChargepointMeterInformation("meterSerialNumber", "meterType");
    EXPECT_EQ(get()->getMeterSerialNumber(), "meterSerialNumber");
    EXPECT_EQ(get()->getMeterType(), "meterType");
}

TEST_P(Configuration, setChargepointModemInformation) {
    ASSERT_NE(get(), nullptr);
    // initial values are from the JSON unit test config files
    EXPECT_EQ(get()->getICCID(), std::nullopt);
    EXPECT_EQ(get()->getIMSI(), std::nullopt);

    get()->setChargepointModemInformation("ICCID", "IMSI");
    EXPECT_EQ(get()->getICCID(), "ICCID");
    EXPECT_EQ(get()->getIMSI(), "IMSI");
}

class ConfigurationWithoutChargeBoxSerialNumber : public Configuration {
protected:
    fs::path user_config_path;

    void SetUp() override {
        fs::path cfg{CONFIG_DIR_V16};
        cfg /= "config.json";
        std::ifstream ifs(cfg);
        auto config = nlohmann::json::parse(ifs);
        config["Internal"].erase("ChargeBoxSerialNumber");
        config["Internal"]["ChargePointSerialNumber"] = "cpSerialNumber";

        const auto* test_info = testing::UnitTest::GetInstance()->current_test_info();
        std::string name = std::string(test_info->test_suite_name()) + "_" + test_info->name();
        std::replace(name.begin(), name.end(), '/', '_');
        user_config_path = fs::temp_directory_path() / (name + "_user_config.json");
        std::ofstream(user_config_path) << "{}";

        v16_config =
            std::make_unique<ocpp::v16::ChargePointConfiguration>(config.dump(), CONFIG_DIR_V16, user_config_path);
        device_model = std::make_unique<MemoryStorage>();
        device_model->clear("Internal", "ChargeBoxSerialNumber");
        device_model->set("Internal", "ChargePointSerialNumber", "cpSerialNumber");
        createV2Config();
    }

    void TearDown() override {
        fs::remove(user_config_path);
    }
};

TEST_P(ConfigurationWithoutChargeBoxSerialNumber, UnsetChargeBoxSerialNumberIsReportedAsAbsent) {
    ASSERT_NE(get(), nullptr);
    EXPECT_EQ(get()->getChargeBoxSerialNumber(), std::nullopt);
    EXPECT_EQ(get()->getChargeBoxSerialNumberKeyValue(), std::nullopt);
    EXPECT_EQ(get()->get("ChargeBoxSerialNumber"), std::nullopt);
    // the lookups above must not create the key
    EXPECT_EQ(get()->getChargeBoxSerialNumber(), std::nullopt);
}

TEST_P(ConfigurationWithoutChargeBoxSerialNumber, SerialNumberFallsBackToChargePointSerialNumber) {
    ASSERT_NE(get(), nullptr);
    EXPECT_EQ(get()->get("ChargeBoxSerialNumber"), std::nullopt);
    EXPECT_EQ(get()->getSerialNumber(), "cpSerialNumber");
    EXPECT_EQ(get()->getChargePointSerialNumber(), "cpSerialNumber");
}

INSTANTIATE_TEST_SUITE_P(Config, ConfigurationWithoutChargeBoxSerialNumber, testing::Values("sql", "json"));

} // namespace
