// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

/// \file test_charge_point_boot_notification.cpp
/// \brief Tests of the BootNotification content built by ChargePointImpl.

#include "charge_point_test_base.hpp"

namespace ocpp {
namespace v16 {

class ChargePointBootNotificationTest : public ChargePointTestBase {
protected:
    nlohmann::json boot_payload() {
        auto charge_point = make_charge_point();
        charge_point->init({{0, ChargePointStatus::Available}, {1, ChargePointStatus::Available}}, {});
        charge_point->start({}, BootReasonEnum::PowerUp, {});
        charge_point->on_websocket_connected(0, ocpp::v2::NetworkConnectionProfile{}, ocpp::OcppProtocolVersion::v16);
        EXPECT_TRUE(wait_for_action_count("BootNotification", 1, WAIT_TIMEOUT));
        EXPECT_TRUE(wait_for_all_answered());
        const auto payload = last_payload("BootNotification");
        charge_point->stop();
        {
            const std::lock_guard<std::mutex> lock(mtx);
            EXPECT_TRUE(escaped_exceptions.empty());
        }
        EXPECT_TRUE(payload.has_value());
        return payload.value_or(nlohmann::json::object());
    }
};

TEST_F(ChargePointBootNotificationTest, EmptyOptionalInformationIsOmitted) {
    configuration->setChargepointInformation("vendor", "model", "", "", "");
    configuration->setChargepointMeterInformation("", "");
    configuration->setChargepointModemInformation("", "");
    const auto payload = boot_payload();
    for (const auto* field : {"chargePointSerialNumber", "chargeBoxSerialNumber", "firmwareVersion", "iccid", "imsi",
                              "meterType", "meterSerialNumber"}) {
        EXPECT_FALSE(payload.contains(field)) << field;
    }
    EXPECT_EQ(payload.at("chargePointVendor"), "vendor");
    EXPECT_EQ(payload.at("chargePointModel"), "model");
}

TEST_F(ChargePointBootNotificationTest, MissingOptionalInformationIsOmitted) {
    ASSERT_FALSE(configuration->getChargePointSerialNumber().has_value());
    ASSERT_FALSE(configuration->getICCID().has_value());
    ASSERT_FALSE(configuration->getIMSI().has_value());
    ASSERT_FALSE(configuration->getMeterSerialNumber().has_value());
    ASSERT_FALSE(configuration->getMeterType().has_value());

    const auto payload = boot_payload();
    for (const auto* field : {"chargePointSerialNumber", "iccid", "imsi", "meterType", "meterSerialNumber"}) {
        EXPECT_FALSE(payload.contains(field)) << field;
    }
    EXPECT_EQ(payload.at("chargeBoxSerialNumber"), "cp001");
    EXPECT_EQ(payload.at("firmwareVersion"), "0.1");
}

TEST_F(ChargePointBootNotificationTest, NonEmptyOptionalInformationIsSent) {
    configuration->setChargepointInformation("vendor", "model", "point", "box", "firmware");
    configuration->setChargepointMeterInformation("meter", "type");
    configuration->setChargepointModemInformation("iccid", "imsi");
    const auto payload = boot_payload();
    EXPECT_EQ(payload.at("chargePointSerialNumber"), "point");
    EXPECT_EQ(payload.at("chargeBoxSerialNumber"), "box");
    EXPECT_EQ(payload.at("firmwareVersion"), "firmware");
    EXPECT_EQ(payload.at("iccid"), "iccid");
    EXPECT_EQ(payload.at("imsi"), "imsi");
    EXPECT_EQ(payload.at("meterSerialNumber"), "meter");
    EXPECT_EQ(payload.at("meterType"), "type");
}

TEST_F(ChargePointBootNotificationTest, OnlyEmptyModemFieldIsOmitted) {
    configuration->setChargepointModemInformation("8914800000000000000", "");
    const auto payload = boot_payload();
    EXPECT_EQ(payload.value("iccid", ""), "8914800000000000000");
    EXPECT_FALSE(payload.contains("imsi"));
}

} // namespace v16
} // namespace ocpp
