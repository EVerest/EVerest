// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "everest_api_types/evse_manager/codec.hpp"
#include "everest_api_types/utilities/codec.hpp"
#include "nlohmann/json.hpp"
#include <gtest/gtest.h>

using namespace everest::lib::API::V1_0::types::evse_manager;

namespace {

constexpr std::string_view session_info_without_reserved = R"({
    "state": "Unplugged",
    "charged_energy_wh": 0,
    "discharged_energy_wh": 0,
    "latest_total_w": 0,
    "session_duration_s": 0,
    "timestamp": "2026-10-06T08:00:00.000Z"
})";

} // namespace

TEST(evse_manager, session_info_without_reserved_defaults_to_false) {
    SessionInfo result;
    result.reserved = true;
    ASSERT_TRUE(everest::lib::API::deserialize(std::string(session_info_without_reserved), result));

    EXPECT_FALSE(result.reserved);
    EXPECT_EQ(result.state, EvseStateEnum::Unplugged);
}

TEST(evse_manager, session_info_with_reserved_is_read) {
    auto payload = nlohmann::json::parse(session_info_without_reserved);
    payload["reserved"] = true;

    SessionInfo result;
    ASSERT_TRUE(everest::lib::API::deserialize(payload.dump(), result));

    EXPECT_TRUE(result.reserved);
}

TEST(evse_manager, session_info_serialization_emits_reserved) {
    SessionInfo info{};
    info.state = EvseStateEnum::Unplugged;

    EXPECT_EQ(nlohmann::json::parse(serialize(info)).at("reserved"), false);

    info.reserved = true;
    EXPECT_EQ(nlohmann::json::parse(serialize(info)).at("reserved"), true);
}

TEST(evse_manager, session_info_without_reservation_omits_it) {
    SessionInfo info{};
    info.state = EvseStateEnum::Unplugged;
    info.reserved = true;

    EXPECT_FALSE(nlohmann::json::parse(serialize(info)).contains("reservation"));

    SessionInfo result;
    ASSERT_TRUE(everest::lib::API::deserialize(std::string(session_info_without_reserved), result));
    EXPECT_FALSE(result.reservation.has_value());
}

TEST(evse_manager, session_info_reservation_round_trips) {
    SessionInfo info{};
    info.state = EvseStateEnum::Unplugged;
    info.reserved = true;
    info.reservation = Reservation{7, "RFID1", "PARENT1", "2026-10-06T09:00:00.000Z"};

    const auto payload = nlohmann::json::parse(serialize(info));
    EXPECT_EQ(payload.at("reservation").at("id"), 7);
    EXPECT_EQ(payload.at("reservation").at("id_token"), "RFID1");
    EXPECT_EQ(payload.at("reservation").at("parent_id_token"), "PARENT1");
    EXPECT_EQ(payload.at("reservation").at("expiry_time"), "2026-10-06T09:00:00.000Z");

    SessionInfo result;
    ASSERT_TRUE(everest::lib::API::deserialize(payload.dump(), result));
    ASSERT_TRUE(result.reservation.has_value());
    EXPECT_EQ(result.reservation->id, 7);
    EXPECT_EQ(result.reservation->id_token, "RFID1");
    EXPECT_EQ(result.reservation->parent_id_token, "PARENT1");
    EXPECT_EQ(result.reservation->expiry_time, "2026-10-06T09:00:00.000Z");
}

TEST(evse_manager, reservation_without_parent_id_token_omits_it) {
    const Reservation reservation{7, "RFID1", std::nullopt, "2026-10-06T09:00:00.000Z"};

    const auto payload = nlohmann::json::parse(serialize(reservation));
    EXPECT_FALSE(payload.contains("parent_id_token"));

    Reservation result;
    ASSERT_TRUE(everest::lib::API::deserialize(payload.dump(), result));
    EXPECT_FALSE(result.parent_id_token.has_value());
}

TEST(evse_manager, session_event_reservation_round_trips) {
    SessionEvent event{};
    event.uuid = "";
    event.timestamp = "2026-10-06T08:00:00.000Z";
    event.event = SessionEventEnum::ReservationStart;
    event.reservation = Reservation{7, "RFID1", std::nullopt, "2026-10-06T09:00:00.000Z"};

    const auto payload = nlohmann::json::parse(serialize(event));
    EXPECT_EQ(payload.at("reservation").at("id"), 7);
    EXPECT_EQ(payload.at("reservation").at("id_token"), "RFID1");

    SessionEvent result;
    ASSERT_TRUE(everest::lib::API::deserialize(payload.dump(), result));
    ASSERT_TRUE(result.reservation.has_value());
    EXPECT_EQ(result.reservation->id, 7);
    EXPECT_EQ(result.reservation->id_token, "RFID1");
}

TEST(evse_manager, session_event_transaction_resumed_round_trips) {
    SessionEvent event{};
    event.uuid = "session-1";
    event.timestamp = "2026-10-06T08:00:00.000Z";
    event.event = SessionEventEnum::TransactionResumed;
    event.transaction_resumed.emplace();
    event.transaction_resumed->id_token_hash = "hash-of-token";
    event.transaction_resumed->start_meter_value.timestamp = "2026-10-06T08:00:00.000Z";

    const auto payload = nlohmann::json::parse(serialize(event));
    EXPECT_EQ(payload.at("event"), "TransactionResumed");
    EXPECT_EQ(payload.at("transaction_resumed").at("id_token_hash"), "hash-of-token");
    EXPECT_FALSE(payload.contains("transaction_started"));

    SessionEvent result;
    ASSERT_TRUE(everest::lib::API::deserialize(payload.dump(), result));
    EXPECT_EQ(result.event, SessionEventEnum::TransactionResumed);
    ASSERT_TRUE(result.transaction_resumed.has_value());
    EXPECT_EQ(result.transaction_resumed->id_token_hash, "hash-of-token");
    EXPECT_FALSE(result.transaction_started.has_value());
}

TEST(evse_manager, session_resumed_event_round_trips) {
    SessionEvent event{};
    event.uuid = "";
    event.timestamp = "2026-10-06T08:00:00.000Z";
    event.event = SessionEventEnum::SessionResumed;

    const auto payload = nlohmann::json::parse(serialize(event));
    EXPECT_EQ(payload.at("event"), "SessionResumed");

    SessionEvent result;
    ASSERT_TRUE(everest::lib::API::deserialize(payload.dump(), result));
    EXPECT_EQ(result.event, SessionEventEnum::SessionResumed);
}

TEST(evse_manager, transaction_resumed_round_trips) {
    TransactionResumed resumed{};
    resumed.id_token_type = everest::lib::API::V1_0::types::auth::IdTokenType::ISO14443;
    resumed.authorization_type = everest::lib::API::V1_0::types::auth::AuthorizationType::RFID;
    resumed.id_token_hash = "hash-of-token";
    resumed.parent_id_token_hash = "hash-of-parent";
    resumed.start_meter_value.timestamp = "2026-10-06T08:00:00.000Z";
    resumed.start_meter_value.energy_Wh_import.total = 1234.0F;
    resumed.paused_by_evse = true;
    resumed.interrupted_signed_meter_value.emplace();
    resumed.interrupted_signed_meter_value->signed_meter_data = "closed record";
    resumed.interrupted_signed_meter_value->signing_method = "ECDSA";
    resumed.interrupted_signed_meter_value->encoding_method = "OCMF";
    resumed.interrupted_start_signed_meter_value.emplace();
    resumed.interrupted_start_signed_meter_value->signed_meter_data = "start record";
    resumed.interrupted_start_signed_meter_value->signing_method = "ECDSA";
    resumed.interrupted_start_signed_meter_value->encoding_method = "OCMF";

    const auto payload = nlohmann::json::parse(serialize(resumed));
    EXPECT_EQ(payload.at("id_token_type"), "ISO14443");
    EXPECT_EQ(payload.at("authorization_type"), "RFID");
    EXPECT_EQ(payload.at("id_token_hash"), "hash-of-token");
    EXPECT_EQ(payload.at("parent_id_token_hash"), "hash-of-parent");
    EXPECT_EQ(payload.at("paused_by_evse"), true);
    EXPECT_EQ(payload.at("interrupted_signed_meter_value").at("signed_meter_data"), "closed record");
    EXPECT_EQ(payload.at("interrupted_start_signed_meter_value").at("signed_meter_data"), "start record");

    TransactionResumed result;
    ASSERT_TRUE(everest::lib::API::deserialize(payload.dump(), result));
    EXPECT_EQ(result.id_token_type, resumed.id_token_type);
    EXPECT_EQ(result.authorization_type, resumed.authorization_type);
    EXPECT_EQ(result.id_token_hash, "hash-of-token");
    EXPECT_EQ(result.parent_id_token_hash, "hash-of-parent");
    EXPECT_FLOAT_EQ(result.start_meter_value.energy_Wh_import.total, 1234.0F);
    EXPECT_TRUE(result.paused_by_evse);
    ASSERT_TRUE(result.interrupted_signed_meter_value.has_value());
    EXPECT_EQ(result.interrupted_signed_meter_value->signed_meter_data, "closed record");
    ASSERT_TRUE(result.interrupted_start_signed_meter_value.has_value());
    EXPECT_EQ(result.interrupted_start_signed_meter_value->signed_meter_data, "start record");
}

TEST(evse_manager, transaction_resumed_omits_unset_optional_fields) {
    TransactionResumed resumed{};
    resumed.start_meter_value.timestamp = "2026-10-06T08:00:00.000Z";

    const auto payload = nlohmann::json::parse(serialize(resumed));
    EXPECT_FALSE(payload.contains("parent_id_token_hash"));
    EXPECT_FALSE(payload.contains("interrupted_signed_meter_value"));
    EXPECT_FALSE(payload.contains("interrupted_start_signed_meter_value"));
}

TEST(evse_manager, transaction_resumed_without_required_field_is_rejected) {
    TransactionResumed resumed{};
    resumed.start_meter_value.timestamp = "2026-10-06T08:00:00.000Z";
    auto payload = nlohmann::json::parse(serialize(resumed));
    payload.erase("id_token_hash");

    TransactionResumed result;
    EXPECT_FALSE(everest::lib::API::deserialize(payload.dump(), result));
}
