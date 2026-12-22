// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gtest/gtest.h>

#include <everest/helpers/helpers.hpp>
#include <resume_transaction.hpp>
#include <utils/date.hpp>

namespace {
using namespace module;
using namespace std::chrono_literals;

const ResumeSituations all_situations{ResumeSituation::PowerLoss, ResumeSituation::Crash, ResumeSituation::Restart,
                                      ResumeSituation::Reboot, ResumeSituation::Unknown};

TEST(ParseResumeSituations, NeverIsEmpty) {
    EXPECT_EQ(parse_resume_situations("Never"), ResumeSituations{});
}

TEST(ParseResumeSituations, AlwaysIncludesUnknown) {
    EXPECT_EQ(parse_resume_situations("Always"), all_situations);
}

TEST(ParseResumeSituations, SingleValues) {
    EXPECT_EQ(parse_resume_situations("PowerLoss"), ResumeSituations{ResumeSituation::PowerLoss});
    EXPECT_EQ(parse_resume_situations("Crash"), ResumeSituations{ResumeSituation::Crash});
    EXPECT_EQ(parse_resume_situations("Restart"), ResumeSituations{ResumeSituation::Restart});
    EXPECT_EQ(parse_resume_situations("Reboot"), ResumeSituations{ResumeSituation::Reboot});
}

TEST(ParseResumeSituations, ListWithWhitespace) {
    EXPECT_EQ(parse_resume_situations("PowerLoss,Crash"),
              (ResumeSituations{ResumeSituation::PowerLoss, ResumeSituation::Crash}));
    EXPECT_EQ(parse_resume_situations(" PowerLoss , Reboot "),
              (ResumeSituations{ResumeSituation::PowerLoss, ResumeSituation::Reboot}));
    EXPECT_EQ(parse_resume_situations("Crash,Crash"), ResumeSituations{ResumeSituation::Crash});
}

TEST(ParseResumeSituations, InvalidValues) {
    EXPECT_FALSE(parse_resume_situations("").has_value());
    EXPECT_FALSE(parse_resume_situations("Unknown").has_value());
    EXPECT_FALSE(parse_resume_situations("powerloss").has_value());
    EXPECT_FALSE(parse_resume_situations("PowerLoss,Foo").has_value());
    EXPECT_FALSE(parse_resume_situations("Crash,").has_value());
    EXPECT_FALSE(parse_resume_situations("Never,Crash").has_value());
    EXPECT_FALSE(parse_resume_situations("Always,Crash").has_value());
    EXPECT_FALSE(parse_resume_situations("Always,Never").has_value());
}

TEST(ResumeSituationToString, NamesMatchConfigValues) {
    EXPECT_EQ(resume_situation_to_string(ResumeSituation::PowerLoss), "PowerLoss");
    EXPECT_EQ(resume_situation_to_string(ResumeSituation::Crash), "Crash");
    EXPECT_EQ(resume_situation_to_string(ResumeSituation::Restart), "Restart");
    EXPECT_EQ(resume_situation_to_string(ResumeSituation::Reboot), "Reboot");
    EXPECT_EQ(resume_situation_to_string(ResumeSituation::Unknown), "Unknown");
}

StoredTransaction stored_on_boot(const std::optional<std::string>& boot_id, bool clean_shutdown) {
    StoredTransaction stored;
    stored.session_uuid = "session-1";
    stored.boot_id = boot_id;
    stored.clean_shutdown = clean_shutdown;
    return stored;
}

TEST(DetectResumeSituation, FromBootIdAndCleanShutdown) {
    EXPECT_EQ(detect_resume_situation(stored_on_boot("boot-1", false), "boot-2"), ResumeSituation::PowerLoss);
    EXPECT_EQ(detect_resume_situation(stored_on_boot("boot-1", false), "boot-1"), ResumeSituation::Crash);
    EXPECT_EQ(detect_resume_situation(stored_on_boot("boot-1", true), "boot-1"), ResumeSituation::Restart);
    EXPECT_EQ(detect_resume_situation(stored_on_boot("boot-1", true), "boot-2"), ResumeSituation::Reboot);
}

TEST(DetectResumeSituation, MissingBootIdIsUnknown) {
    EXPECT_EQ(detect_resume_situation(stored_on_boot(std::nullopt, false), "boot-2"), ResumeSituation::Unknown);
    EXPECT_EQ(detect_resume_situation(stored_on_boot("boot-1", false), std::nullopt), ResumeSituation::Unknown);
}

TEST(StoredTransactionJson, RoundTrip) {
    StoredTransaction stored = stored_on_boot("boot-1", true);
    types::authorization::ProvidedIdToken token;
    token.id_token.value = "TOKEN";
    token.id_token.type = types::authorization::IdTokenType::ISO14443;
    token.authorization_type = types::authorization::AuthorizationType::RFID;
    token.parent_id_token = types::authorization::IdToken{"PARENT", types::authorization::IdTokenType::Central};
    stored.id_token = to_stored_id_token(token);
    stored.transaction_started_at = "2026-11-24T10:00:00.000Z";
    stored.last_alive = "2026-11-24T10:05:00.000Z";

    const nlohmann::json j = stored;
    const StoredTransaction parsed = j;

    EXPECT_EQ(parsed.session_uuid, "session-1");
    ASSERT_TRUE(parsed.id_token.has_value());
    EXPECT_EQ(parsed.id_token->hash, everest::helpers::id_token_match_hash("TOKEN"));
    EXPECT_EQ(parsed.id_token->parent_hash, everest::helpers::id_token_match_hash("PARENT"));
    EXPECT_EQ(parsed.id_token->type, types::authorization::IdTokenType::ISO14443);
    EXPECT_EQ(parsed.id_token->authorization_type, types::authorization::AuthorizationType::RFID);
    EXPECT_EQ(parsed.transaction_started_at, "2026-11-24T10:00:00.000Z");
    EXPECT_EQ(parsed.last_alive, "2026-11-24T10:05:00.000Z");
    EXPECT_EQ(parsed.boot_id, "boot-1");
    EXPECT_TRUE(parsed.clean_shutdown);
    EXPECT_FALSE(parsed.resume_after_reset);
}

TEST(StoredTransactionJson, ResumeAfterResetRoundTrip) {
    StoredTransaction stored = stored_on_boot("boot-1", true);
    stored.resume_after_reset = true;
    stored.energy_transfer_paused = true;
    const nlohmann::json j = stored;
    const StoredTransaction parsed = j;
    EXPECT_TRUE(parsed.resume_after_reset);
    EXPECT_TRUE(parsed.energy_transfer_paused);
}

TEST(StoredTransactionJson, ExternalPauseRoundTrip) {
    StoredTransaction stored = stored_on_boot("boot-1", true);
    stored.paused_externally = true;
    const nlohmann::json j = stored;
    const StoredTransaction parsed = j;
    EXPECT_TRUE(parsed.paused_externally);
}

TEST(StoredTransactionJson, NoExternalPauseIsNotWritten) {
    const nlohmann::json j = stored_on_boot("boot-1", true);
    EXPECT_FALSE(j.contains("paused_externally"));
    EXPECT_FALSE(j.get<StoredTransaction>().paused_externally);
}

TEST(StoredTransactionJson, StopRequestRoundTrip) {
    StoredTransaction stored = stored_on_boot("boot-1", true);
    EXPECT_FALSE(nlohmann::json(stored).contains("stop_requested"));
    stored.stop_requested = types::evse_manager::StopTransactionReason::HardReset;
    const nlohmann::json j = stored;
    EXPECT_EQ(j.get<StoredTransaction>().stop_requested, types::evse_manager::StopTransactionReason::HardReset);
}

TEST(StoredTransactionJson, ResumptionPolicyRoundTrip) {
    StoredTransaction stored = stored_on_boot("boot-1", false);
    stored.allow_energy_transfer_resumption = false;
    stored.max_outage = 60s;
    const nlohmann::json j = stored;
    const StoredTransaction parsed = j;
    EXPECT_FALSE(parsed.allow_energy_transfer_resumption);
    EXPECT_EQ(parsed.max_outage, 60s);
}

TEST(StoredTransactionJson, DefaultResumptionPolicyIsNotWritten) {
    const nlohmann::json j = stored_on_boot("boot-1", false);
    EXPECT_FALSE(j.contains("allow_energy_transfer_resumption"));
    EXPECT_FALSE(j.contains("max_outage_s"));
    const StoredTransaction parsed = j;
    EXPECT_TRUE(parsed.allow_energy_transfer_resumption);
    EXPECT_FALSE(parsed.max_outage.has_value());
}

TEST(StoredTransactionJson, EvccIdHashRoundTrip) {
    StoredTransaction stored = stored_on_boot("boot-1", false);
    stored.evcc_id_hash = evcc_id_match_hash("AA:BB:CC:DD:EE:FF");
    const nlohmann::json j = stored;
    EXPECT_EQ(j.at("evcc_id_hash"), evcc_id_match_hash("AA:BB:CC:DD:EE:FF"));
    const StoredTransaction parsed = j;
    EXPECT_EQ(parsed.evcc_id_hash, stored.evcc_id_hash);
}

TEST(StoredTransactionJson, MissingEvccIdHashIsNotWritten) {
    const nlohmann::json j = stored_on_boot("boot-1", false);
    EXPECT_FALSE(j.contains("evcc_id_hash"));
    const StoredTransaction parsed = j;
    EXPECT_FALSE(parsed.evcc_id_hash.has_value());
}

TEST(StoredTransactionJson, StartMeterValueIsStoredWithoutSignedData) {
    StoredTransaction stored = stored_on_boot("boot-1", false);
    types::powermeter::Powermeter meter_value;
    meter_value.timestamp = "2026-12-16T10:00:00.000Z";
    meter_value.meter_id = "METER-1";
    meter_value.energy_Wh_import.total = 1234.5F;
    meter_value.energy_Wh_import.L1 = 400.0F;
    types::units::Energy energy_export;
    energy_export.total = 12.5F;
    meter_value.energy_Wh_export = energy_export;
    types::units::Power power;
    power.total = 11000.0F;
    meter_value.power_W = power;
    types::units_signed::SignedMeterValue signed_meter_value;
    signed_meter_value.signed_meter_data = "OCMF|SECRET";
    signed_meter_value.signing_method = "";
    signed_meter_value.encoding_method = "OCMF";
    meter_value.signed_meter_value = signed_meter_value;
    stored.start_meter_value = meter_value;

    const nlohmann::json j = stored;
    EXPECT_EQ(j.dump().find("SECRET"), std::string::npos);
    const StoredTransaction parsed = j;
    ASSERT_TRUE(parsed.start_meter_value.has_value());
    const auto& start = parsed.start_meter_value.value();
    EXPECT_EQ(start.timestamp, meter_value.timestamp);
    EXPECT_FLOAT_EQ(start.energy_Wh_import.total, 1234.5F);
    EXPECT_EQ(start.energy_Wh_import.L1, 400.0F);
    ASSERT_TRUE(start.energy_Wh_export.has_value());
    EXPECT_FLOAT_EQ(start.energy_Wh_export->total, 12.5F);
    EXPECT_FALSE(start.signed_meter_value.has_value());
    EXPECT_FALSE(start.power_W.has_value());
    EXPECT_FALSE(start.meter_id.has_value());
}

TEST(EvccIdMatchHash, IgnoresSeparatorsAndCase) {
    const auto hash = evcc_id_match_hash("AA:BB:CC:DD:EE:FF");
    EXPECT_EQ(evcc_id_match_hash("aabbccddeeff"), hash);
    EXPECT_EQ(evcc_id_match_hash("aa-bb-cc-dd-ee-ff"), hash);
    EXPECT_NE(evcc_id_match_hash("AA:BB:CC:DD:EE:00"), hash);
    EXPECT_EQ(hash.find("aabb"), std::string::npos);
}

TEST(ResumptionPolicy, IdentificationIsRequiredOnlyWithStoredEvccId) {
    StoredTransaction stored = stored_on_boot("boot-1", false);
    EXPECT_FALSE(resume_requires_ev_identification(stored));
    stored.evcc_id_hash = evcc_id_match_hash("AA:BB:CC:DD:EE:FF");
    EXPECT_TRUE(resume_requires_ev_identification(stored));
}

TEST(ResumptionPolicy, UnidentifiedEvResumesPausedOnlyIfConfigured) {
    StoredTransaction stored = stored_on_boot("boot-1", false);
    EXPECT_FALSE(resumes_paused(stored, false, true));
    EXPECT_TRUE(resumes_paused(stored, false, false));
    // an identified EV is not affected
    EXPECT_FALSE(resumes_paused(stored, true, false));
    // also after a reset with resumption (OCPP 2.1 B13)
    stored.resume_after_reset = true;
    EXPECT_TRUE(resumes_paused(stored, false, false));
    EXPECT_FALSE(resumes_paused(stored, true, false));
}

TEST(ResumptionPolicy, AppliesToTheRecord) {
    StoredTransaction stored = stored_on_boot("boot-1", false);
    apply_resumption_policy(stored, ResumptionPolicy{false, 60s});
    EXPECT_FALSE(stored.allow_energy_transfer_resumption);
    EXPECT_EQ(stored.max_outage, 60s);
    apply_resumption_policy(stored, ResumptionPolicy{true, 0s});
    EXPECT_TRUE(stored.allow_energy_transfer_resumption);
    EXPECT_FALSE(stored.max_outage.has_value());
}

TEST(ResumptionPolicy, ResumesPausedFollowsThePolicyOrTheReset) {
    StoredTransaction stored = stored_on_boot("boot-1", false);
    EXPECT_FALSE(resumes_paused(stored));
    stored.allow_energy_transfer_resumption = false;
    EXPECT_TRUE(resumes_paused(stored));
    // the reset carries its own decision
    stored.resume_after_reset = true;
    stored.energy_transfer_paused = false;
    EXPECT_FALSE(resumes_paused(stored));
    stored.energy_transfer_paused = true;
    EXPECT_TRUE(resumes_paused(stored));
}

TEST(StoredTransactionJson, PolicyExtensionsRoundTrip) {
    StoredTransaction stored = stored_on_boot("boot-1", false);
    stored.allow_resumption = false;
    stored.random_delay_range = 30s;
    const nlohmann::json j = stored;
    EXPECT_FALSE(j.at("allow_resumption").get<bool>());
    EXPECT_EQ(j.at("random_delay_range_s").get<int>(), 30);
    const StoredTransaction parsed = j;
    EXPECT_FALSE(parsed.allow_resumption);
    EXPECT_EQ(parsed.random_delay_range, 30s);
}

TEST(StoredTransactionJson, DefaultPolicyExtensionsAreNotWritten) {
    const nlohmann::json j = stored_on_boot("boot-1", false);
    EXPECT_FALSE(j.contains("allow_resumption"));
    EXPECT_FALSE(j.contains("random_delay_range_s"));
    const StoredTransaction parsed = j;
    EXPECT_TRUE(parsed.allow_resumption);
    EXPECT_FALSE(parsed.random_delay_range.has_value());
}

TEST(ResumptionPolicy, ExtensionsApplyToTheRecord) {
    StoredTransaction stored = stored_on_boot("boot-1", false);
    apply_resumption_policy(stored, ResumptionPolicy{true, 60s, 30s, false});
    EXPECT_FALSE(stored.allow_resumption);
    EXPECT_EQ(stored.random_delay_range, 30s);
    apply_resumption_policy(stored, ResumptionPolicy{true, 60s});
    EXPECT_TRUE(stored.allow_resumption);
    EXPECT_FALSE(stored.random_delay_range.has_value());
}

TEST(ResumptionPolicy, RandomDelayRangeOnlyWithEnergyTransfer) {
    StoredTransaction stored = stored_on_boot("boot-1", false);
    EXPECT_EQ(resume_random_delay_range(stored), 0s);
    stored.random_delay_range = 30s;
    EXPECT_EQ(resume_random_delay_range(stored), 30s);
    // paused anyway: energy transfer waits for the CSMS, not for a delay
    stored.allow_energy_transfer_resumption = false;
    EXPECT_EQ(resume_random_delay_range(stored), 0s);
    stored.allow_energy_transfer_resumption = true;
    EXPECT_EQ(resume_random_delay_range(stored, false, false), 0s);
    // a reset with resumption is not an unexpected restart
    stored.resume_after_reset = true;
    EXPECT_EQ(resume_random_delay_range(stored), 0s);
}

TEST(StoredTransactionJson, KeepsNoIdTokenValue) {
    StoredTransaction stored = stored_on_boot("boot-1", false);
    types::authorization::ProvidedIdToken token;
    token.id_token.value = "SECRETTOKEN";
    token.id_token.type = types::authorization::IdTokenType::ISO14443;
    token.authorization_type = types::authorization::AuthorizationType::RFID;
    token.parent_id_token = types::authorization::IdToken{"SECRETPARENT", types::authorization::IdTokenType::Central};
    stored.id_token = to_stored_id_token(token);

    const auto dump = nlohmann::json(stored).dump();
    EXPECT_EQ(dump.find("SECRET"), std::string::npos);
}

TEST(StoredTransactionJson, PlainIdTokenIsNotRead) {
    const StoredTransaction parsed = nlohmann::json{
        {"session_uuid", "session-1"},
        {"id_token", {{"id_token", {{"value", "TOKEN"}, {"type", "ISO14443"}}}, {"authorization_type", "RFID"}}}};
    EXPECT_FALSE(parsed.id_token.has_value());
}

TEST(StoredIdToken, ResumedTokenHasTypesButNoValue) {
    types::authorization::ProvidedIdToken token;
    token.id_token.value = "TOKEN";
    token.id_token.type = types::authorization::IdTokenType::ISO14443;
    token.authorization_type = types::authorization::AuthorizationType::PlugAndCharge;
    const auto resumed = to_resumed_id_token(to_stored_id_token(token));
    EXPECT_TRUE(resumed.id_token.value.empty());
    EXPECT_EQ(resumed.id_token.type, types::authorization::IdTokenType::ISO14443);
    EXPECT_EQ(resumed.authorization_type, types::authorization::AuthorizationType::PlugAndCharge);
    EXPECT_FALSE(resumed.parent_id_token.has_value());
}

TEST(TransactionResumed, CarriesTheStoredTransactionAndTheInterruption) {
    types::authorization::ProvidedIdToken token;
    token.id_token.value = "TOKEN";
    token.id_token.type = types::authorization::IdTokenType::ISO14443;
    token.authorization_type = types::authorization::AuthorizationType::PlugAndCharge;
    token.parent_id_token = types::authorization::IdToken{"PARENT", types::authorization::IdTokenType::Central};
    StoredTransaction transaction;
    transaction.id_token = to_stored_id_token(token);
    types::powermeter::Powermeter start;
    start.energy_Wh_import.total = 1234.0F;
    transaction.start_meter_value = start;
    InterruptedMeterTransaction interrupted;
    interrupted.signed_meter_value = types::units_signed::SignedMeterValue{"closed record", "ECDSA", "OCMF"};
    interrupted.start_signed_meter_value = types::units_signed::SignedMeterValue{"start record", "ECDSA", "OCMF"};

    const auto resumed = to_transaction_resumed(transaction, {}, true, interrupted);

    EXPECT_EQ(resumed.id_token_type, types::authorization::IdTokenType::ISO14443);
    EXPECT_EQ(resumed.authorization_type, types::authorization::AuthorizationType::PlugAndCharge);
    EXPECT_EQ(resumed.id_token_hash, everest::helpers::id_token_match_hash("TOKEN"));
    EXPECT_EQ(resumed.parent_id_token_hash, everest::helpers::id_token_match_hash("PARENT"));
    EXPECT_FLOAT_EQ(resumed.start_meter_value.energy_Wh_import.total, 1234.0F);
    EXPECT_TRUE(resumed.paused_by_evse);
    ASSERT_TRUE(resumed.interrupted_signed_meter_value.has_value());
    EXPECT_EQ(resumed.interrupted_signed_meter_value->signed_meter_data, "closed record");
    ASSERT_TRUE(resumed.interrupted_start_signed_meter_value.has_value());
    EXPECT_EQ(resumed.interrupted_start_signed_meter_value->signed_meter_data, "start record");
}

TEST(TransactionResumed, LatestMeterValueWithoutStoredStartValue) {
    StoredTransaction transaction;
    types::powermeter::Powermeter latest;
    latest.energy_Wh_import.total = 99.0F;

    const auto resumed = to_transaction_resumed(transaction, latest, false, {});

    EXPECT_FLOAT_EQ(resumed.start_meter_value.energy_Wh_import.total, 99.0F);
    EXPECT_FALSE(resumed.paused_by_evse);
    EXPECT_FALSE(resumed.parent_id_token_hash.has_value());
    EXPECT_FALSE(resumed.interrupted_signed_meter_value.has_value());
    EXPECT_FALSE(resumed.interrupted_start_signed_meter_value.has_value());
}

TEST(StoredTransactionJson, OptionalFieldsMayBeMissing) {
    const StoredTransaction parsed = nlohmann::json{{"session_uuid", "session-1"}};
    EXPECT_EQ(parsed.session_uuid, "session-1");
    EXPECT_FALSE(parsed.id_token.has_value());
    EXPECT_FALSE(parsed.last_alive.has_value());
    EXPECT_FALSE(parsed.boot_id.has_value());
    EXPECT_FALSE(parsed.clean_shutdown);
    EXPECT_FALSE(parsed.resume_after_reset);
}

struct DecideResumeTest : public testing::Test {
    const std::chrono::time_point<date::utc_clock> now = Everest::Date::from_rfc3339("2026-11-24T10:10:00.000Z");
    StoredTransaction stored = stored_on_boot("boot-1", false);
    ResumeLimits limits{{ResumeSituation::PowerLoss}, 300s};

    void SetUp() override {
        types::authorization::ProvidedIdToken token;
        token.id_token.value = "TOKEN";
        token.id_token.type = types::authorization::IdTokenType::ISO14443;
        token.authorization_type = types::authorization::AuthorizationType::RFID;
        stored.id_token = to_stored_id_token(token);
        stored.last_alive = "2026-11-24T10:06:00.000Z";
    }
};

TEST_F(DecideResumeTest, ResumesAllowedSituationWithinOutage) {
    const auto decision = decide_resume(stored, "boot-2", limits, now);
    EXPECT_TRUE(decision.resume);
}

TEST_F(DecideResumeTest, NeverResumesWhenDisabled) {
    limits.situations = {};
    const auto decision = decide_resume(stored, "boot-2", limits, now);
    EXPECT_FALSE(decision.resume);
    EXPECT_FALSE(decision.reason.empty());
}

TEST_F(DecideResumeTest, TransactionWithARequestedStopIsNeverResumed) {
    limits.situations = parse_resume_situations("Always").value();
    ASSERT_TRUE(decide_resume(stored, "boot-2", limits, now).resume);
    stored.stop_requested = types::evse_manager::StopTransactionReason::Remote;
    const auto decision = decide_resume(stored, "boot-2", limits, now);
    EXPECT_FALSE(decision.resume);
    EXPECT_EQ(decision.reason, "a stop was requested with reason Remote");
    // stopped after it was kept for a reset
    stored.resume_after_reset = true;
    EXPECT_FALSE(decide_resume(stored, "boot-2", limits, now).resume);
}

TEST_F(DecideResumeTest, InvalidConfigurationIsReportedAsSuch) {
    limits.situations = {};
    limits.valid_configuration = false;
    const auto decision = decide_resume(stored, "boot-2", limits, now);
    EXPECT_FALSE(decision.resume);
    EXPECT_NE(decision.reason.find("invalid"), std::string::npos);
    EXPECT_EQ(decision.reason.find("Never"), std::string::npos);
}

TEST_F(DecideResumeTest, SituationNotConfigured) {
    const auto decision = decide_resume(stored, "boot-1", limits, now);
    EXPECT_FALSE(decision.resume);
    EXPECT_NE(decision.reason.find("Crash"), std::string::npos);
}

// The stop reason of a transaction that is not resumed follows the situation, also when another check ends it
TEST_F(DecideResumeTest, DecisionReportsTheSituation) {
    EXPECT_EQ(decide_resume(stored, "boot-2", limits, now).situation, ResumeSituation::PowerLoss);
    EXPECT_EQ(decide_resume(stored, "boot-1", limits, now).situation, ResumeSituation::Crash);
    limits.situations = {};
    EXPECT_EQ(decide_resume(stored, "boot-1", limits, now).situation, ResumeSituation::Crash);
    EXPECT_EQ(decide_resume(stored, std::nullopt, limits, now).situation, ResumeSituation::Unknown);
    stored.id_token.reset();
    stored.clean_shutdown = true;
    EXPECT_EQ(decide_resume(stored, "boot-2", limits, now).situation, ResumeSituation::Reboot);
}

// OCPP 2.1 E17.FR.21: power loss; E17.FR.22: restart caused by the station, e.g. a software fault
TEST(StopReasonAfterRestart, PowerLossOnlyWhenPowerWasLostOrTheSituationIsUnknown) {
    using types::evse_manager::StopTransactionReason;
    EXPECT_EQ(stop_reason_after_restart(ResumeSituation::PowerLoss), StopTransactionReason::PowerLoss);
    EXPECT_EQ(stop_reason_after_restart(ResumeSituation::Unknown), StopTransactionReason::PowerLoss);
    EXPECT_EQ(stop_reason_after_restart(ResumeSituation::Crash), StopTransactionReason::Reboot);
    EXPECT_EQ(stop_reason_after_restart(ResumeSituation::Restart), StopTransactionReason::Reboot);
    EXPECT_EQ(stop_reason_after_restart(ResumeSituation::Reboot), StopTransactionReason::Reboot);
}

TEST_F(DecideResumeTest, PolicyOfTheRecordCanForbidResumption) {
    stored.allow_resumption = false;
    const auto decision = decide_resume(stored, "boot-2", limits, now);
    EXPECT_FALSE(decision.resume);
    EXPECT_EQ(decision.reason, "the resumption policy of the transaction does not allow resumption");
}

TEST_F(DecideResumeTest, ResetWithResumptionIgnoresThePolicyThatForbidsResumption) {
    stored.allow_resumption = false;
    stored.resume_after_reset = true;
    EXPECT_TRUE(decide_resume(stored, "boot-1", limits, now).resume);
}

TEST_F(DecideResumeTest, LegacyRecordWithoutTokenIsNotResumed) {
    stored.id_token.reset();
    EXPECT_FALSE(decide_resume(stored, "boot-2", limits, now).resume);
}

TEST_F(DecideResumeTest, OutageTooLong) {
    stored.last_alive = "2026-11-24T10:04:59.000Z";
    EXPECT_FALSE(decide_resume(stored, "boot-2", limits, now).resume);
}

TEST_F(DecideResumeTest, OutageExactlyAtLimit) {
    stored.last_alive = "2026-11-24T10:05:00.000Z";
    EXPECT_TRUE(decide_resume(stored, "boot-2", limits, now).resume);
}

// e.g. a board without a real-time clock before NTP has set the time
TEST_F(DecideResumeTest, ClockBeforeLastAliveIsNotPlausible) {
    stored.last_alive = "2026-11-24T10:11:00.000Z";
    const auto decision = decide_resume(stored, "boot-2", limits, now);
    EXPECT_FALSE(decision.resume);
    EXPECT_NE(decision.reason.find("resume_transaction_max_outage_s"), std::string::npos) << decision.reason;
}

TEST_F(DecideResumeTest, MissingLastAliveWithLimit) {
    stored.last_alive.reset();
    EXPECT_FALSE(decide_resume(stored, "boot-2", limits, now).resume);
}

TEST_F(DecideResumeTest, ZeroLimitDisablesOutageCheck) {
    limits.max_outage = 0s;
    stored.last_alive = "2020-01-01T00:00:00.000Z";
    EXPECT_TRUE(decide_resume(stored, "boot-2", limits, now).resume);
    stored.last_alive.reset();
    EXPECT_TRUE(decide_resume(stored, "boot-2", limits, now).resume);
}

TEST_F(DecideResumeTest, LowerLimitOfTheRecordApplies) {
    stored.max_outage = 60s;
    const auto decision = decide_resume(stored, "boot-2", limits, now);
    EXPECT_FALSE(decision.resume);
    EXPECT_NE(decision.reason.find("60 s"), std::string::npos) << decision.reason;
}

TEST_F(DecideResumeTest, LowerConfiguredLimitApplies) {
    stored.max_outage = 600s;
    stored.last_alive = "2026-11-24T10:04:59.000Z";
    EXPECT_FALSE(decide_resume(stored, "boot-2", limits, now).resume);
}

TEST_F(DecideResumeTest, LimitOfTheRecordAppliesWithoutConfiguredLimit) {
    limits.max_outage = 0s;
    stored.max_outage = 60s;
    EXPECT_FALSE(decide_resume(stored, "boot-2", limits, now).resume);
    stored.max_outage = 300s;
    EXPECT_TRUE(decide_resume(stored, "boot-2", limits, now).resume);
}

TEST_F(DecideResumeTest, ResetWithResumptionIgnoresTheLimitOfTheRecord) {
    stored.resume_after_reset = true;
    stored.max_outage = 1s;
    EXPECT_TRUE(decide_resume(stored, "boot-2", limits, now).resume);
}

TEST_F(DecideResumeTest, UnknownSituationOnlyResumedByAlways) {
    EXPECT_FALSE(decide_resume(stored, std::nullopt, limits, now).resume);
    limits.situations = all_situations;
    EXPECT_TRUE(decide_resume(stored, std::nullopt, limits, now).resume);
}

TEST_F(DecideResumeTest, ResetWithResumptionIgnoresSituationsAndOutage) {
    stored.resume_after_reset = true;
    stored.last_alive = "2020-01-01T00:00:00.000Z";
    limits.situations = {};
    const auto decision = decide_resume(stored, "boot-1", limits, now);
    EXPECT_TRUE(decision.resume);
    EXPECT_NE(decision.reason.find("reset"), std::string::npos);
}

TEST_F(DecideResumeTest, ResetWithResumptionIgnoresInvalidConfiguration) {
    stored.resume_after_reset = true;
    limits.valid_configuration = false;
    EXPECT_TRUE(decide_resume(stored, "boot-1", limits, now).resume);
}

TEST_F(DecideResumeTest, ResetWithResumptionNeedsIdToken) {
    stored.resume_after_reset = true;
    stored.id_token.reset();
    EXPECT_FALSE(decide_resume(stored, "boot-1", limits, now).resume);
}

} // namespace
