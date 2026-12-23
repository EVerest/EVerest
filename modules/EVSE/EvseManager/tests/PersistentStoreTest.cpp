// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#include <sys/stat.h>

#include <PersistentStore.hpp>
#include <everest/helpers/helpers.hpp>
#include <utils/date.hpp>

#include "StoreAdapterStub.hpp"

namespace {
using namespace module;

struct PersistentStoreTest : public testing::Test {
    stub::StoreAdapterStub adapter;
    std::vector<std::unique_ptr<kvsIntf>> kvs;
    std::unique_ptr<PersistentStore> store;

    void SetUp() override {
        kvs.push_back(std::make_unique<kvsIntf>(&adapter, Requirement{"store", 0}, "EVSE", std::nullopt));
        store = std::make_unique<PersistentStore>(kvs, "EVSE", "boot-2", PersistentStore::Writes::Immediate);
    }

    static StoredTransaction transaction() {
        StoredTransaction stored;
        stored.session_uuid = "session-1";
        types::authorization::ProvidedIdToken token;
        token.id_token.value = "TOKEN";
        token.id_token.type = types::authorization::IdTokenType::ISO14443;
        token.authorization_type = types::authorization::AuthorizationType::RFID;
        stored.id_token = to_stored_id_token(token);
        stored.boot_id = "boot-1";
        stored.clean_shutdown = true;
        return stored;
    }
};

// kvs calls answered over MQTT must not block the state machine that changes the record
TEST_F(PersistentStoreTest, BackgroundWritesDoNotBlockTheCaller) {
    stub::BlockingStoreAdapterStub blocking;
    std::vector<std::unique_ptr<kvsIntf>> blocking_kvs;
    blocking_kvs.push_back(std::make_unique<kvsIntf>(&blocking, Requirement{"store", 0}, "EVSE", std::nullopt));
    PersistentStore background(blocking_kvs, "EVSE", "boot-2");

    background.store_transaction(transaction());
    background.touch_last_alive();
    background.mark_clean_shutdown();
    EXPECT_TRUE(blocking.values.empty());

    blocking.release();
    background.flush();
    ASSERT_EQ(blocking.values.count("EVSE_session"), 1);
    EXPECT_TRUE(blocking.values.at("EVSE_session").at("clean_shutdown").get<bool>());
}

// shutdown() must not wait longer than the manager waits for the module
TEST_F(PersistentStoreTest, FlushWithTimeoutReportsAWriteThatIsNotFinished) {
    stub::BlockingStoreAdapterStub blocking;
    std::vector<std::unique_ptr<kvsIntf>> blocking_kvs;
    blocking_kvs.push_back(std::make_unique<kvsIntf>(&blocking, Requirement{"store", 0}, "EVSE", std::nullopt));
    PersistentStore background(blocking_kvs, "EVSE", "boot-2");

    background.store_transaction(transaction());
    EXPECT_FALSE(background.flush(std::chrono::milliseconds(50)));

    blocking.release();
    EXPECT_TRUE(background.flush(std::chrono::seconds(5)));
    EXPECT_EQ(blocking.values.count("EVSE_session"), 1);
}

// e.g. a full file system: the caller must not rely on the record
TEST_F(PersistentStoreTest, FlushReportsAFailedWrite) {
    adapter.failing_stores = 1;
    store->store_transaction(transaction());
    EXPECT_FALSE(store->flush(std::chrono::seconds(1)));

    store->touch_last_alive();
    EXPECT_TRUE(store->flush(std::chrono::seconds(1)));
}

TEST_F(PersistentStoreTest, BackgroundFlushReportsAFailedWrite) {
    stub::BlockingStoreAdapterStub blocking;
    blocking.failing_stores = 1;
    blocking.release();
    std::vector<std::unique_ptr<kvsIntf>> blocking_kvs;
    blocking_kvs.push_back(std::make_unique<kvsIntf>(&blocking, Requirement{"store", 0}, "EVSE", std::nullopt));
    PersistentStore background(blocking_kvs, "EVSE", "boot-2");

    background.store_transaction(transaction());
    EXPECT_FALSE(background.flush(std::chrono::seconds(5)));

    background.touch_last_alive();
    EXPECT_TRUE(background.flush(std::chrono::seconds(5)));
}

TEST_F(PersistentStoreTest, BackgroundClearIsWrittenInOrder) {
    stub::BlockingStoreAdapterStub blocking;
    blocking.release();
    std::vector<std::unique_ptr<kvsIntf>> blocking_kvs;
    blocking_kvs.push_back(std::make_unique<kvsIntf>(&blocking, Requirement{"store", 0}, "EVSE", std::nullopt));
    PersistentStore background(blocking_kvs, "EVSE", "boot-2");

    background.store_transaction(transaction());
    background.clear_session();
    background.flush();
    EXPECT_EQ(blocking.values.at("EVSE_session"), "");
}

TEST_F(PersistentStoreTest, NothingStored) {
    EXPECT_FALSE(store->get_transaction().has_value());
}

TEST_F(PersistentStoreTest, StoreStampsBootIdAndLastAlive) {
    const auto before = date::utc_clock::now();
    store->store_transaction(transaction());

    ASSERT_TRUE(adapter.values.count("EVSE_session"));
    EXPECT_TRUE(adapter.values["EVSE_session"].is_object());

    // a fresh store reads it back from the kvs, not from its cache
    PersistentStore reloaded(kvs, "EVSE", "boot-3", PersistentStore::Writes::Immediate);
    const auto stored = reloaded.get_transaction();
    ASSERT_TRUE(stored.has_value());
    EXPECT_EQ(stored->session_uuid, "session-1");
    ASSERT_TRUE(stored->id_token.has_value());
    EXPECT_EQ(stored->id_token->hash, everest::helpers::id_token_match_hash("TOKEN"));
    EXPECT_EQ(stored->boot_id, "boot-2");
    EXPECT_FALSE(stored->clean_shutdown);
    ASSERT_TRUE(stored->last_alive.has_value());
    EXPECT_GE(Everest::Date::from_rfc3339(stored->last_alive.value()), before - std::chrono::seconds(1));
}

TEST_F(PersistentStoreTest, LegacySessionString) {
    adapter.values["EVSE_session"] = "legacy-session";
    const auto stored = store->get_transaction();
    ASSERT_TRUE(stored.has_value());
    EXPECT_EQ(stored->session_uuid, "legacy-session");
    EXPECT_FALSE(stored->id_token.has_value());
    EXPECT_FALSE(stored->boot_id.has_value());
}

// e.g. written by another version: the transaction is still finished at startup
TEST_F(PersistentStoreTest, RecordThatCannotBeParsedKeepsItsSessionId) {
    adapter.values["EVSE_session"] = {{"session_uuid", "session-1"}, {"id_token", {{"hash", "abc"}}}};
    const auto stored = store->get_transaction();
    ASSERT_TRUE(stored.has_value());
    EXPECT_EQ(stored->session_uuid, "session-1");
    EXPECT_FALSE(stored->id_token.has_value());
}

TEST_F(PersistentStoreTest, RecordWithoutSessionIdMeansNoTransaction) {
    adapter.values["EVSE_session"] = {{"id_token", {{"hash", "abc"}}}};
    EXPECT_FALSE(store->get_transaction().has_value());
}

TEST_F(PersistentStoreTest, RecordWithoutSessionIdIsRemoved) {
    adapter.values["EVSE_session"] = {{"id_token", {{"hash", "abc"}}}};
    store->get_transaction();
    EXPECT_EQ(adapter.values.at("EVSE_session"), "");
}

TEST_F(PersistentStoreTest, RecordThatCannotBeParsedButHasASessionIdIsKept) {
    const json record = {{"session_uuid", "session-1"}, {"id_token", {{"hash", "abc"}}}};
    adapter.values["EVSE_session"] = record;
    store->get_transaction();
    EXPECT_EQ(adapter.values.at("EVSE_session"), record);
}

TEST_F(PersistentStoreTest, ClearedSession) {
    store->store_transaction(transaction());
    store->clear_session();
    EXPECT_FALSE(store->get_transaction().has_value());
    PersistentStore reloaded(kvs, "EVSE", "boot-3", PersistentStore::Writes::Immediate);
    EXPECT_FALSE(reloaded.get_transaction().has_value());
}

TEST_F(PersistentStoreTest, EmptyLegacyValueMeansNoSession) {
    adapter.values["EVSE_session"] = "";
    EXPECT_FALSE(store->get_transaction().has_value());
}

TEST_F(PersistentStoreTest, MarkCleanShutdown) {
    store->store_transaction(transaction());
    store->mark_clean_shutdown();
    PersistentStore reloaded(kvs, "EVSE", "boot-3", PersistentStore::Writes::Immediate);
    const auto stored = reloaded.get_transaction();
    ASSERT_TRUE(stored.has_value());
    EXPECT_TRUE(stored->clean_shutdown);
    EXPECT_EQ(stored->session_uuid, "session-1");
}

TEST_F(PersistentStoreTest, MarkCleanShutdownAfterLoad) {
    store->store_transaction(transaction());
    PersistentStore reloaded(kvs, "EVSE", "boot-3", PersistentStore::Writes::Immediate);
    ASSERT_TRUE(reloaded.get_transaction().has_value());
    reloaded.mark_clean_shutdown();
    EXPECT_TRUE(adapter.values["EVSE_session"].at("clean_shutdown").get<bool>());
}

TEST_F(PersistentStoreTest, MarkCleanShutdownWithoutTransactionWritesNothing) {
    store->mark_clean_shutdown();
    store->touch_last_alive();
    EXPECT_TRUE(adapter.stored_keys.empty());
}

TEST_F(PersistentStoreTest, TouchLastAlive) {
    store->store_transaction(transaction());
    adapter.values["EVSE_session"]["last_alive"] = "2020-01-01T00:00:00.000Z";
    PersistentStore reloaded(kvs, "EVSE", "boot-2", PersistentStore::Writes::Immediate);
    ASSERT_TRUE(reloaded.get_transaction().has_value());
    reloaded.touch_last_alive();
    EXPECT_NE(adapter.values["EVSE_session"].at("last_alive").get<std::string>(), "2020-01-01T00:00:00.000Z");
}

TEST_F(PersistentStoreTest, StartMeterValue) {
    store->store_transaction(transaction());
    types::powermeter::Powermeter meter;
    meter.timestamp = "2026-11-24T10:00:00.000Z";
    meter.energy_Wh_import.total = 1234.0F;
    store->set_start_meter_value(meter);

    PersistentStore reloaded(kvs, "EVSE", "boot-3", PersistentStore::Writes::Immediate);
    const auto stored = reloaded.get_transaction();
    ASSERT_TRUE(stored.has_value());
    ASSERT_TRUE(stored->start_meter_value.has_value());
    EXPECT_FLOAT_EQ(stored->start_meter_value->energy_Wh_import.total, 1234.0F);
}

TEST_F(PersistentStoreTest, StartMeterValueWithoutTransactionWritesNothing) {
    types::powermeter::Powermeter meter;
    meter.timestamp = "2026-11-24T10:00:00.000Z";
    store->set_start_meter_value(meter);
    EXPECT_TRUE(adapter.stored_keys.empty());
}

TEST_F(PersistentStoreTest, EvccIdHash) {
    store->store_transaction(transaction());
    store->set_evcc_id_hash(evcc_id_match_hash("AA:BB:CC:DD:EE:FF"));

    PersistentStore reloaded(kvs, "EVSE", "boot-3", PersistentStore::Writes::Immediate);
    const auto stored = reloaded.get_transaction();
    ASSERT_TRUE(stored.has_value());
    EXPECT_EQ(stored->evcc_id_hash, evcc_id_match_hash("AA:BB:CC:DD:EE:FF"));
}

TEST_F(PersistentStoreTest, SameEvccIdHashIsNotWrittenAgain) {
    store->store_transaction(transaction());
    store->set_evcc_id_hash(evcc_id_match_hash("AA:BB:CC:DD:EE:FF"));
    const auto writes = adapter.stored_keys.size();
    store->set_evcc_id_hash(evcc_id_match_hash("AA:BB:CC:DD:EE:FF"));
    EXPECT_EQ(adapter.stored_keys.size(), writes);
}

TEST_F(PersistentStoreTest, DifferentEvccIdHashDoesNotReplaceTheStoredOne) {
    store->store_transaction(transaction());
    store->set_evcc_id_hash(evcc_id_match_hash("AA:BB:CC:DD:EE:FF"));
    const auto writes = adapter.stored_keys.size();

    store->set_evcc_id_hash(evcc_id_match_hash("11:22:33:44:55:66"));

    EXPECT_EQ(adapter.stored_keys.size(), writes);
    EXPECT_EQ(store->get_transaction()->evcc_id_hash, evcc_id_match_hash("AA:BB:CC:DD:EE:FF"));
}

TEST_F(PersistentStoreTest, EvccIdHashWithoutTransactionWritesNothing) {
    store->set_evcc_id_hash(evcc_id_match_hash("AA:BB:CC:DD:EE:FF"));
    EXPECT_TRUE(adapter.stored_keys.empty());
}

TEST_F(PersistentStoreTest, ExternalPauseIsStoredAndLifted) {
    store->store_transaction(transaction());
    store->set_paused_externally(true);
    EXPECT_TRUE(adapter.values["EVSE_session"].value("paused_externally", false));
    EXPECT_TRUE(store->get_transaction()->paused_externally);

    store->set_paused_externally(false);
    EXPECT_FALSE(adapter.values["EVSE_session"].value("paused_externally", false));
}

TEST_F(PersistentStoreTest, UnchangedExternalPauseIsNotWrittenAgain) {
    store->store_transaction(transaction());
    store->set_paused_externally(true);
    const auto writes = adapter.stored_keys.size();
    store->set_paused_externally(true);
    EXPECT_EQ(adapter.stored_keys.size(), writes);
}

TEST_F(PersistentStoreTest, ExternalPauseWithoutTransactionWritesNothing) {
    store->set_paused_externally(true);
    EXPECT_TRUE(adapter.stored_keys.empty());
}

TEST_F(PersistentStoreTest, StoreTransactionKeepsTheExternalPause) {
    auto stored = transaction();
    stored.paused_externally = true;
    store->store_transaction(stored);
    EXPECT_TRUE(adapter.values["EVSE_session"].value("paused_externally", false));
}

TEST_F(PersistentStoreTest, StopRequestIsStored) {
    store->store_transaction(transaction());
    store->set_stop_requested(types::evse_manager::StopTransactionReason::Remote);
    store->touch_last_alive();
    PersistentStore reloaded(kvs, "EVSE", "boot-3", PersistentStore::Writes::Immediate);
    EXPECT_EQ(reloaded.get_transaction()->stop_requested, types::evse_manager::StopTransactionReason::Remote);
}

TEST_F(PersistentStoreTest, StopRequestWithoutTransactionWritesNothing) {
    store->set_stop_requested(types::evse_manager::StopTransactionReason::Remote);
    EXPECT_TRUE(adapter.stored_keys.empty());
}

TEST_F(PersistentStoreTest, MarkResumeAfterReset) {
    store->store_transaction(transaction());
    adapter.values["EVSE_session"]["last_alive"] = "2020-01-01T00:00:00.000Z";
    PersistentStore reloaded(kvs, "EVSE", "boot-2", PersistentStore::Writes::Immediate);
    ASSERT_TRUE(reloaded.get_transaction().has_value());
    EXPECT_TRUE(reloaded.mark_resume_after_reset(true));

    const auto& value = adapter.values["EVSE_session"];
    EXPECT_TRUE(value.at("resume_after_reset").get<bool>());
    EXPECT_TRUE(value.at("energy_transfer_paused").get<bool>());
    EXPECT_NE(value.at("last_alive").get<std::string>(), "2020-01-01T00:00:00.000Z");
}

TEST_F(PersistentStoreTest, StoreTransactionClearsResumeAfterReset) {
    auto stored = transaction();
    stored.resume_after_reset = true;
    stored.energy_transfer_paused = true;
    store->store_transaction(stored);
    EXPECT_FALSE(adapter.values["EVSE_session"].value("resume_after_reset", false));
    EXPECT_FALSE(adapter.values["EVSE_session"].value("energy_transfer_paused", false));
}

TEST_F(PersistentStoreTest, ClearResumeAfterReset) {
    store->store_transaction(transaction());
    ASSERT_TRUE(store->mark_resume_after_reset(true));
    store->clear_resume_after_reset();

    const auto& value = adapter.values["EVSE_session"];
    EXPECT_FALSE(value.value("resume_after_reset", false));
    EXPECT_FALSE(value.value("energy_transfer_paused", false));
    ASSERT_TRUE(store->get_transaction().has_value());
    EXPECT_FALSE(store->get_transaction()->resume_after_reset);
}

TEST_F(PersistentStoreTest, ClearResumeAfterResetWithoutTransactionStoresNothing) {
    store->clear_resume_after_reset();
    EXPECT_TRUE(adapter.stored_keys.empty());
}

TEST_F(PersistentStoreTest, MarkResumeAfterResetWithoutTransactionFails) {
    EXPECT_FALSE(store->mark_resume_after_reset(false));
    EXPECT_TRUE(adapter.stored_keys.empty());
}

// it would not be resumed after the reset
TEST_F(PersistentStoreTest, MarkResumeAfterResetWithoutIdTokenFails) {
    auto stored = transaction();
    stored.id_token.reset();
    store->store_transaction(stored);
    EXPECT_FALSE(store->mark_resume_after_reset(false));
    EXPECT_FALSE(adapter.values["EVSE_session"].value("resume_after_reset", false));
}

TEST_F(PersistentStoreTest, ResumptionPolicyIsKeptForLaterTransactions) {
    EXPECT_FALSE(store->get_resumption_policy().has_value());
    store->set_resumption_policy(ResumptionPolicy{false, std::chrono::seconds(60)});
    const auto policy = store->get_resumption_policy();
    ASSERT_TRUE(policy.has_value());
    EXPECT_FALSE(policy->allow_energy_transfer);
    EXPECT_EQ(policy->max_outage, std::chrono::seconds(60));
}

TEST_F(PersistentStoreTest, ResumptionPolicyAppliesToTheStoredTransaction) {
    store->set_resumption_policy(ResumptionPolicy{false, std::chrono::seconds(60)});
    store->store_transaction(transaction());
    const auto& value = adapter.values["EVSE_session"];
    EXPECT_FALSE(value.at("allow_energy_transfer_resumption").get<bool>());
    EXPECT_EQ(value.at("max_outage_s").get<int>(), 60);
}

TEST_F(PersistentStoreTest, ResumptionPolicyExtensionsAreStored) {
    store->set_resumption_policy(ResumptionPolicy{true, std::chrono::seconds(60), std::chrono::seconds(30), false});
    store->store_transaction(transaction());
    const auto& value = adapter.values["EVSE_session"];
    EXPECT_FALSE(value.at("allow_resumption").get<bool>());
    EXPECT_EQ(value.at("random_delay_range_s").get<int>(), 30);
}

TEST_F(PersistentStoreTest, ResumptionPolicyChangeRewritesTheRecord) {
    store->store_transaction(transaction());
    adapter.stored_keys.clear();
    store->set_resumption_policy(ResumptionPolicy{false, std::chrono::seconds(60)});
    ASSERT_EQ(adapter.stored_keys.size(), 1);
    EXPECT_FALSE(adapter.values["EVSE_session"].at("allow_energy_transfer_resumption").get<bool>());
}

TEST_F(PersistentStoreTest, ResumptionPolicyWithoutTransactionStoresNothing) {
    store->set_resumption_policy(ResumptionPolicy{false, std::chrono::seconds(60)});
    EXPECT_TRUE(adapter.stored_keys.empty());
}

// A record loaded after a restart keeps the policy of the run that wrote it until the CSMS sets one again
TEST_F(PersistentStoreTest, StoreTransactionKeepsThePolicyOfTheRecordWithoutAPolicyOfThisRun) {
    auto stored = transaction();
    stored.allow_energy_transfer_resumption = false;
    stored.max_outage = std::chrono::seconds(60);
    store->store_transaction(stored);
    const auto& value = adapter.values["EVSE_session"];
    EXPECT_FALSE(value.at("allow_energy_transfer_resumption").get<bool>());
    EXPECT_EQ(value.at("max_outage_s").get<int>(), 60);
}

TEST_F(PersistentStoreTest, ClearResumeAfterResetKeepsTheResumptionPolicy) {
    store->set_resumption_policy(ResumptionPolicy{false, std::chrono::seconds(0)});
    store->store_transaction(transaction());
    ASSERT_TRUE(store->mark_resume_after_reset(false));
    store->clear_resume_after_reset();
    const auto record = store->get_transaction();
    ASSERT_TRUE(record.has_value());
    EXPECT_FALSE(record->allow_energy_transfer_resumption);
    EXPECT_TRUE(resumes_paused(record.value()));
}

TEST_F(PersistentStoreTest, WithoutKvsNothingIsStored) {
    std::vector<std::unique_ptr<kvsIntf>> no_kvs;
    PersistentStore inactive(no_kvs, "EVSE", "boot-2");
    inactive.store_transaction(transaction());
    inactive.mark_clean_shutdown();
    inactive.touch_last_alive();
    EXPECT_FALSE(inactive.mark_resume_after_reset(false));
    EXPECT_FALSE(inactive.get_transaction().has_value());
}

// EvseManager keeps the record in a file of its own, independent of the kvs provider
struct PersistentFileStoreTest : public testing::Test {
    stub::StoreAdapterStub adapter;
    std::vector<std::unique_ptr<kvsIntf>> kvs;
    std::filesystem::path directory;
    std::filesystem::path file;

    void SetUp() override {
        kvs.push_back(std::make_unique<kvsIntf>(&adapter, Requirement{"store", 0}, "EVSE", std::nullopt));
        std::string pattern = (std::filesystem::temp_directory_path() / "evse_store_XXXXXX").string();
        ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
        directory = std::filesystem::path(pattern) / "sessions";
        file = directory / "EVSE_session.json";
    }

    void TearDown() override {
        std::filesystem::remove_all(directory.parent_path());
    }

    std::unique_ptr<PersistentStore> make_store(const std::string& boot_id = "boot-2",
                                                PersistentStore::Writes writes = PersistentStore::Writes::Immediate) {
        return std::make_unique<PersistentStore>(kvs, "EVSE", PersistentStore::FileStorage{directory}, boot_id, writes);
    }

    std::string file_content() const {
        std::ifstream in(file);
        std::stringstream content;
        content << in.rdbuf();
        return content.str();
    }

    static StoredTransaction transaction() {
        return PersistentStoreTest::transaction();
    }
};

TEST_F(PersistentFileStoreTest, NothingStored) {
    EXPECT_FALSE(make_store()->get_transaction().has_value());
}

TEST_F(PersistentFileStoreTest, StoredTransactionSurvivesARestart) {
    make_store()->store_transaction(transaction());

    const auto stored = make_store("boot-3")->get_transaction();
    ASSERT_TRUE(stored.has_value());
    EXPECT_EQ(stored->session_uuid, "session-1");
    EXPECT_EQ(stored->boot_id, "boot-2");
    ASSERT_TRUE(stored->id_token.has_value());
    EXPECT_EQ(stored->id_token->hash, everest::helpers::id_token_match_hash("TOKEN"));
}

TEST_F(PersistentFileStoreTest, FileIsPrivateAndHoldsNoTokenValue) {
    make_store()->store_transaction(transaction());
    ASSERT_TRUE(std::filesystem::exists(file));
    struct stat status {};
    ASSERT_EQ(::stat(file.c_str(), &status), 0);
    EXPECT_EQ(status.st_mode & 0777, 0600);
    EXPECT_EQ(file_content().find("TOKEN"), std::string::npos);
}

TEST_F(PersistentFileStoreTest, KvsIsNotWritten) {
    auto store = make_store();
    store->store_transaction(transaction());
    store->mark_clean_shutdown();
    store->clear_session();
    EXPECT_TRUE(adapter.stored_keys.empty());
}

TEST_F(PersistentFileStoreTest, ClearRemovesTheFile) {
    auto store = make_store();
    store->store_transaction(transaction());
    store->clear_session();
    EXPECT_FALSE(std::filesystem::exists(file));
    EXPECT_FALSE(make_store("boot-3")->get_transaction().has_value());
}

TEST_F(PersistentFileStoreTest, CleanShutdownMarkIsOnDiskAfterFlush) {
    auto store = make_store("boot-2", PersistentStore::Writes::Background);
    store->store_transaction(transaction());
    store->mark_clean_shutdown();
    store->flush();

    const auto stored = make_store("boot-3")->get_transaction();
    ASSERT_TRUE(stored.has_value());
    EXPECT_TRUE(stored->clean_shutdown);
}

TEST_F(PersistentFileStoreTest, LeftoverTemporaryFileIsIgnored) {
    std::filesystem::create_directories(directory);
    std::ofstream(directory / "EVSE_session.json.tmp") << "{\"session_uuid\": \"torn";
    EXPECT_FALSE(make_store()->get_transaction().has_value());

    make_store()->store_transaction(transaction());
    const auto stored = make_store("boot-3")->get_transaction();
    ASSERT_TRUE(stored.has_value());
    EXPECT_EQ(stored->session_uuid, "session-1");
}

TEST_F(PersistentFileStoreTest, UnreadableFileMeansNoTransaction) {
    std::filesystem::create_directories(directory);
    std::ofstream(file) << "not json";
    EXPECT_FALSE(make_store()->get_transaction().has_value());
}

struct UnusableFileTest : public PersistentFileStoreTest, public testing::WithParamInterface<std::string> {};

TEST_P(UnusableFileTest, IsRemoved) {
    std::filesystem::create_directories(directory);
    std::ofstream(file) << GetParam();
    ASSERT_TRUE(std::filesystem::exists(file));

    EXPECT_FALSE(make_store()->get_transaction().has_value());

    EXPECT_FALSE(std::filesystem::exists(file));
}

INSTANTIATE_TEST_SUITE_P(PersistentFileStore, UnusableFileTest,
                         testing::Values("not json", "{\"session_uuid\": \"torn", "", "[1, 2]",
                                         "{\"id_token\": {\"hash\": \"abc\"}}", "{\"session_uuid\": \"\"}"));

TEST_F(PersistentFileStoreTest, FileThatCannotBeOpenedIsKept) {
    std::filesystem::create_directories(file);

    EXPECT_FALSE(make_store()->get_transaction().has_value());

    EXPECT_TRUE(std::filesystem::exists(file));
}

// A session ID that a run with the kvs storage left behind is still finished at startup
TEST_F(PersistentFileStoreTest, SessionLeftInTheKvsIsReadAndCleared) {
    adapter.values["EVSE_session"] = "legacy-session";
    auto store = make_store();
    const auto stored = store->get_transaction();
    ASSERT_TRUE(stored.has_value());
    EXPECT_EQ(stored->session_uuid, "legacy-session");
    EXPECT_EQ(adapter.values["EVSE_session"], "");

    store->clear_session();
    EXPECT_FALSE(make_store("boot-3")->get_transaction().has_value());
}

// e.g. left over when clearing it failed at an earlier startup
TEST_F(PersistentFileStoreTest, SessionLeftInTheKvsIsClearedWhenTheFileHoldsOne) {
    make_store()->store_transaction(transaction());
    adapter.values["EVSE_session"] = "stale-session";

    const auto stored = make_store("boot-3")->get_transaction();
    ASSERT_TRUE(stored.has_value());
    EXPECT_EQ(stored->session_uuid, "session-1");
    EXPECT_EQ(adapter.values["EVSE_session"], "");
}

TEST_F(PersistentFileStoreTest, SessionLeftInTheKvsIsClearedWhenTheTransactionEnds) {
    adapter.values["EVSE_session"] = "legacy-session";
    adapter.failing_stores = 1;
    auto store = make_store();
    ASSERT_TRUE(store->get_transaction().has_value());
    EXPECT_EQ(adapter.values["EVSE_session"], "legacy-session");

    store->clear_session();
    EXPECT_EQ(adapter.values["EVSE_session"], "");
    EXPECT_FALSE(make_store("boot-3")->get_transaction().has_value());
}

TEST_F(PersistentFileStoreTest, WorksWithoutKvs) {
    std::vector<std::unique_ptr<kvsIntf>> no_kvs;
    PersistentStore store(no_kvs, "EVSE", PersistentStore::FileStorage{directory}, "boot-2",
                          PersistentStore::Writes::Immediate);
    store.store_transaction(transaction());
    PersistentStore reloaded(no_kvs, "EVSE", PersistentStore::FileStorage{directory}, "boot-3",
                             PersistentStore::Writes::Immediate);
    EXPECT_TRUE(reloaded.get_transaction().has_value());
}

} // namespace
