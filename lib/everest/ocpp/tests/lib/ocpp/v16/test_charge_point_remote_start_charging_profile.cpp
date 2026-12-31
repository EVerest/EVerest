// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

/// \file test_charge_point_remote_start_charging_profile.cpp
/// \brief Tests the charging profile of a RemoteStartTransaction.req at MaxChargingProfilesInstalled.

#include "charge_point_test_base.hpp"

namespace ocpp {
namespace v16 {

namespace {
constexpr std::int32_t CONNECTOR = 1;
constexpr int PROFILE_ID = 1;
constexpr int TX_DEFAULT_STACK_LEVEL = 1;
constexpr int TX_STACK_LEVEL = 0;

nlohmann::json charging_profile(const std::string& purpose, const int stack_level) {
    return nlohmann::json{
        {"chargingProfileId", PROFILE_ID},
        {"stackLevel", stack_level},
        {"chargingProfilePurpose", purpose},
        {"chargingProfileKind", "Relative"},
        {"chargingSchedule",
         {{"chargingRateUnit", "A"}, {"chargingSchedulePeriod", {{{"startPeriod", 0}, {"limit", 16.0}}}}}}};
}
} // namespace

class ChargePointRemoteStartChargingProfileTest : public ChargePointTestBase {
protected:
    void SetUp() override {
        ChargePointTestBase::SetUp();
        std::ifstream ifs(CONFIG_FILE_LOCATION_V16);
        auto config = nlohmann::json::parse(ifs);
        config["SmartCharging"]["MaxChargingProfilesInstalled"] = 1;
        this->configuration = std::make_unique<ChargePointConfiguration>(config.dump(), CONFIG_DIR_V16,
                                                                         this->tmp_dir / "user_config.json");
    }

    /// \brief Send a call with \p action and \p payload and return the status of the charge point's answer, empty
    /// without a CallResult
    std::string status_of(const std::string& action, const nlohmann::json& payload) {
        const auto message_id = "message-" + std::to_string(this->next_message_id++);
        this->to_charge_point(nlohmann::json::array({2, message_id, action, payload}).dump());
        const auto answer = wait_for_answer(message_id);
        if (not answer.has_value() or answer->at(0) != 3) {
            return {};
        }
        return answer->at(2).at("status").get<std::string>();
    }

    int next_message_id{0};
};

// 7.8: the chargingProfileId is unique, so the profile replaces the installed one with its id
TEST_F(ChargePointRemoteStartChargingProfileTest, ProfileWithIdOfInstalledProfileReplacesIt) {
    auto charge_point = make_charge_point();
    charge_point->register_provide_token_callback([](const std::string&, std::vector<std::int32_t>, bool) {});
    charge_point->start({{0, ChargePointStatus::Available}, {CONNECTOR, ChargePointStatus::Available}},
                        BootReasonEnum::PowerUp, {});
    charge_point->on_websocket_connected(0, ocpp::v2::NetworkConnectionProfile{}, ocpp::OcppProtocolVersion::v16);
    ASSERT_TRUE(wait_for_action_count("BootNotification", 1, WAIT_TIMEOUT));
    ASSERT_TRUE(wait_for_all_answered());

    ASSERT_EQ(status_of("SetChargingProfile",
                        {{"connectorId", CONNECTOR},
                         {"csChargingProfiles", charging_profile("TxDefaultProfile", TX_DEFAULT_STACK_LEVEL)}}),
              "Accepted");

    EXPECT_EQ(status_of("RemoteStartTransaction", {{"connectorId", CONNECTOR},
                                                   {"idTag", "TAG"},
                                                   {"chargingProfile", charging_profile("TxProfile", TX_STACK_LEVEL)}}),
              "Accepted");

    EXPECT_EQ(status_of("ClearChargingProfile", {{"connectorId", CONNECTOR},
                                                 {"chargingProfilePurpose", "TxDefaultProfile"},
                                                 {"stackLevel", TX_DEFAULT_STACK_LEVEL}}),
              "Unknown");

    charge_point->stop();
}

} // namespace v16
} // namespace ocpp
