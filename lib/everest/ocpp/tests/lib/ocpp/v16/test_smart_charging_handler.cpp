#include <filesystem>
#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <memory>
namespace fs = std::filesystem;

#include <database_handler_mock.hpp>
#include <evse_security_mock.hpp>
#include <limits>
#include <ocpp/common/call_types.hpp>
#include <ocpp/v16/charge_point_configuration.hpp>
#include <ocpp/v16/smart_charging.hpp>
#include <optional>

namespace {
struct SmartChargingHandlerUTest : public ocpp::v16::SmartChargingHandler {
    using SmartChargingHandler::clear_expired_profiles;
    using SmartChargingHandler::get_number_installed_profiles;
    using SmartChargingHandler::SmartChargingHandler;
    SmartChargingHandlerUTest() = delete;
};

} // namespace

namespace ocpp {
namespace v16 {

/**
 * Chargepoint Test Fixture
 *
 * Validate Profile Test Matrix:
 *
 * Positive Boundary Conditions:
 * - PB01 Valid Profile
 * - PB02 Valid Profile No startSchedule & handler allows no startSchedule & profile.chargingProfileKind == Absolute
 * - PB03 Valid Profile No startSchedule & handler allows no startSchedule & profile.chargingProfileKind == Relative
 * - PB04 Absolute ChargePointMaxProfile Profile with connector id 0
 * - PB05 Absolute TxDefaultProfile
 * - PB06 Absolute TxProfile ignore_no_transaction == true
 * - PB07 Absolute TxProfile && connector transaction != nullptr && transaction_id matches
 *
 * Negative Boundary Conditions:
 * - NB01 Valid Profile, ConnectorID gt this->connectors.size()
 * - NB02 Valid Profile, ConnectorID lt 0
 * - NB03 profile.stackLevel lt 0
 * - NB04 profile.stackLevel gt profile_max_stack_level
 * - NB05 profile.chargingProfileKind == Absolute && !profile.chargingSchedule.startSchedule
 * - NB06 Number of installed Profiles is > max_charging_profiles_installed
 * - NB07 Invalid ChargingSchedule
 * - NB08 profile.chargingProfileKind == Recurring && !profile.recurrencyKind
 * - NB09 profile.chargingProfileKind == Recurring && !startSchedule
 * - NB10 profile.chargingProfileKind == Recurring && !startSchedule &&
 * !allow_charging_profile_without_start_schedule
 * - NB11 Absolute ChargePointMaxProfile Profile with connector id not 0
 * - NB12 Absolute TxProfile connector_id == 0
 * - NB13 Absolute TxProfile && connector transaction == nullptr && ignore_no_transaction == true
 *   NB14 Absolute TxProfile && connector transactionId doesn't match && ignore_no_transaction == true
 *   NB15 Absolute TxProfile && connector transaction == nullptr && ignore_no_transaction == false
 *   NB16 Absolute TxProfile && connector transactionId doesn't match && ignore_no_transaction == false
 */
class ChargepointTestFixture : public testing::Test {
protected:
    void SetUp() override {
        std::ifstream ifs(CONFIG_FILE_LOCATION_V16);
        const std::string config_file((std::istreambuf_iterator<char>(ifs)), (std::istreambuf_iterator<char>()));
        this->configuration =
            std::make_unique<ChargePointConfiguration>(config_file, CONFIG_DIR_V16, USER_CONFIG_FILE_LOCATION_V16);
    }

    void addConnector(int id) {
        auto connector = std::make_shared<Connector>(id);

        auto timer = std::unique_ptr<everest::lib::timer::Timer>();

        connector->transaction =
            std::make_shared<Transaction>(-1, id, "test", "test", 1, std::nullopt, ocpp::DateTime(), std::move(timer));
        connectors[id] = connector;
    }

    ChargingSchedule createChargeSchedule() {
        return ChargingSchedule{{}};
    }

    ChargingSchedule createChargeSchedule(ChargingRateUnit chargingRateUnit) {
        std::vector<ChargingSchedulePeriod> chargingSchedulePeriod;
        std::optional<std::int32_t> duration;
        std::optional<ocpp::DateTime> startSchedule;
        std::optional<float> minChargingRate;

        return ChargingSchedule{chargingRateUnit, chargingSchedulePeriod, duration, startSchedule, minChargingRate};
    }

    ChargingProfile createMaxChargingProfile(ChargingSchedule chargingSchedule) {
        auto chargingProfileId = 1;
        auto stackLevel = 1;
        auto chargingProfilePurpose = ChargingProfilePurposeType::ChargePointMaxProfile;
        auto chargingProfileKind = ChargingProfileKindType::Absolute;
        auto recurrencyKind = RecurrencyKindType::Daily;
        return ChargingProfile{chargingProfileId,
                               stackLevel,
                               chargingProfilePurpose,
                               chargingProfileKind,
                               chargingSchedule,
                               {}, // transactionId
                               recurrencyKind,
                               ocpp::DateTime("2024-01-01T00:00:00"),
                               ocpp::DateTime("2024-03-19T00:00:00")};
    }

    ChargingProfile createChargingProfile(ChargingSchedule chargingSchedule) {
        auto chargingProfileId = 1;
        auto stackLevel = 1;
        auto chargingProfilePurpose = ChargingProfilePurposeType::TxDefaultProfile;
        auto chargingProfileKind = ChargingProfileKindType::Absolute;
        auto recurrencyKind = RecurrencyKindType::Daily;
        return ChargingProfile{chargingProfileId,
                               stackLevel,
                               chargingProfilePurpose,
                               chargingProfileKind,
                               chargingSchedule,
                               {}, // transactionId
                               recurrencyKind,
                               ocpp::DateTime("2024-01-01T00:00:00"),
                               ocpp::DateTime("2024-03-19T00:00:00")};
    }

    ChargingProfile createTxChargingProfile(ChargingSchedule chargingSchedule) {
        auto chargingProfileId = 1;
        auto stackLevel = 1;
        auto chargingProfilePurpose = ChargingProfilePurposeType::TxProfile;
        auto chargingProfileKind = ChargingProfileKindType::Absolute;
        auto recurrencyKind = RecurrencyKindType::Daily;
        return ChargingProfile{chargingProfileId,
                               stackLevel,
                               chargingProfilePurpose,
                               chargingProfileKind,
                               chargingSchedule,
                               {}, // transactionId
                               recurrencyKind,
                               ocpp::DateTime("2024-01-01T00:00:00"),
                               ocpp::DateTime("2024-03-19T00:00:00")};
    }

    ChargingProfile createChargingProfile(int id, int stackLevel, ChargingProfilePurposeType chargingProfilePurpose,
                                          ChargingProfileKindType chargingProfileKind,
                                          RecurrencyKindType recurrencyKind, ChargingSchedule chargingSchedule) {
        return ChargingProfile{id,
                               stackLevel,
                               chargingProfilePurpose,
                               chargingProfileKind,
                               chargingSchedule,
                               {}, // transactionId
                               recurrencyKind,
                               ocpp::DateTime("2024-01-01T00:00:00"),
                               ocpp::DateTime("2024-03-19T00:00:00")};
    }

    /**
     * TxDefaultProfile, stack #1: time-of-day limitation to 2 kW, recurring every day from 17:00h to 20:00h.
     *
     * This profile is Example #1 taken from the OCPP 2.0.1 Spec Part 2, page 241.
     */
    ChargingProfile createChargingProfile_Example1() {
        auto chargingRateUnit = ChargingRateUnit::W;
        auto chargingSchedulePeriod = std::vector<ChargingSchedulePeriod>{ChargingSchedulePeriod{0, 2000, 1}};
        auto duration = 1080;
        auto startSchedule = ocpp::DateTime("2024-01-17T17:00:00");
        float minChargingRate = 0;
        auto chargingSchedule =
            ChargingSchedule{chargingRateUnit, chargingSchedulePeriod, duration, startSchedule, minChargingRate};

        auto chargingProfileId = 1;
        auto stackLevel = 1;
        auto chargingProfilePurpose = ChargingProfilePurposeType::TxDefaultProfile;
        auto chargingProfileKind = ChargingProfileKindType::Absolute;
        auto recurrencyKind = RecurrencyKindType::Daily;
        return ChargingProfile{chargingProfileId,
                               stackLevel,
                               chargingProfilePurpose,
                               chargingProfileKind,
                               chargingSchedule,
                               {}, // transactionId
                               recurrencyKind,
                               ocpp::DateTime("2024-01-01T00:00:00"),
                               ocpp::DateTime("2024-03-19T00:00:00")};
    }

    /**
     * TxDefaultProfile, stack #2: overruling Sundays to no limit, recurring every week starting 2020-01-05.
     *
     * This profile is Example #2 taken from the OCPP 2.0.1 Spec Part 2, page 241.
     */
    ChargingProfile createChargingProfile_Example2() {
        auto chargingRateUnit = ChargingRateUnit::W;
        auto chargingSchedulePeriod = std::vector<ChargingSchedulePeriod>{ChargingSchedulePeriod{0, 999999, 1}};
        auto duration = 0;
        auto startSchedule = ocpp::DateTime("2020-01-19T00:00:00");
        float minChargingRate = 0;
        auto chargingSchedule =
            ChargingSchedule{chargingRateUnit, chargingSchedulePeriod, duration, startSchedule, minChargingRate};

        auto chargingProfileId = 11;
        auto stackLevel = 2;
        auto chargingProfilePurpose = ChargingProfilePurposeType::TxDefaultProfile;
        auto chargingProfileKind = ChargingProfileKindType::Recurring;
        auto recurrencyKind = RecurrencyKindType::Weekly;
        return ChargingProfile{chargingProfileId,
                               stackLevel,
                               chargingProfilePurpose,
                               chargingProfileKind,
                               chargingSchedule,
                               {}, // transactionId
                               recurrencyKind,
                               ocpp::DateTime("2024-01-01T00:00:00"),
                               ocpp::DateTime("2024-03-19T00:00:00")};
    }

    SmartChargingHandler* createSmartChargingHandler() {
        const std::string chargepoint_id = "1";
        const fs::path database_path = "na";
        const fs::path init_script_path = "na";
        auto database = std::make_unique<everest::db::sqlite::Connection>(database_path / (chargepoint_id + ".db"));
        std::shared_ptr<DatabaseHandlerMock> database_handler =
            std::make_shared<DatabaseHandlerMock>(std::move(database), init_script_path);
        addConnector(0);
        auto handler = new SmartChargingHandler(connectors, database_handler, *configuration);
        return handler;
    }

    SmartChargingHandler* createSmartChargingHandler(const int number_of_connectors) {
        for (int i = 0; i <= number_of_connectors; i++) {
            addConnector(i);
        }

        const std::string chargepoint_id = "1";
        const fs::path database_path = "na";
        const fs::path init_script_path = "na";

        auto database = std::make_unique<everest::db::sqlite::Connection>(database_path / (chargepoint_id + ".db"));
        std::shared_ptr<DatabaseHandlerMock> database_handler =
            std::make_shared<DatabaseHandlerMock>(std::move(database), init_script_path);
        auto handler = new SmartChargingHandler(connectors, database_handler, *configuration);

        return handler;
    }

    SmartChargingHandler* createSmartChargingHandlerWithChargePointMaxProfile() {
        auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
        const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};
        auto handler = createSmartChargingHandler(10);

        profile.chargingProfilePurpose = ChargingProfilePurposeType::ChargePointMaxProfile;
        profile.chargingProfileKind = ChargingProfileKindType::Absolute;
        handler->add_charge_point_max_profile(profile);

        return handler;
    }

    /// Variant of createSmartChargingHandler that wires up a real in-memory SQLite
    /// DatabaseHandler (not a mock). Useful for tests that assert DB↔memory consistency,
    /// e.g. ClearChargingProfile(connectorId=0) removing both the fan-out copies and the
    /// DB row. Matches the pattern used by ClearingExpiredProfilesStartTime.
    std::unique_ptr<SmartChargingHandler> createSmartChargingHandlerWithRealDb(const int number_of_connectors) {
        for (int i = 0; i <= number_of_connectors; i++) {
            addConnector(i);
        }
        auto database_connection = std::make_unique<everest::db::sqlite::Connection>("file::memory:?cache=shared");
        database_connection->open_connection();
        database_handler = std::make_shared<DatabaseHandler>(std::move(database_connection),
                                                             std::filesystem::path(MIGRATION_FILES_LOCATION_V16), 2);
        database_handler->open_connection();
        return std::make_unique<SmartChargingHandler>(connectors, database_handler, *configuration);
    }

    // Default values used within the tests
    std::map<std::int32_t, std::shared_ptr<Connector>> connectors;
    std::shared_ptr<DatabaseHandler> database_handler;
    std::unique_ptr<ChargePointConfiguration> configuration;

    const int connector_id = 1;
    bool ignore_no_transaction = true;
    const int profile_max_stack_level = 1;
    const int max_charging_profiles_installed = 1;
    const int charging_schedule_max_periods = 1;
    const DateTime date_start_range = ocpp::DateTime("2023-01-01T00:00:00");
    const DateTime date_end_range = ocpp::DateTime("2024-03-19T00:00:00");
};

/**
 * PB01 Valid Profile
 *
 * Happy path simple test
 */
TEST_F(ChargepointTestFixture, ValidateProfile) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};

    addConnector(1);
    auto handler = createSmartChargingHandler();

    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_TRUE(sut);
}

/**
 * PB01 Valid Profile: Example 1
 *
 * This example is taken from the OCPP 2.0.1 Spec page. 241
 */
TEST_F(ChargepointTestFixture, ValidateProfile__example1) {
    auto profile = createChargingProfile_Example1();
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::W};

    addConnector(1);
    auto handler = createSmartChargingHandler();

    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_TRUE(sut);
}

/**
 * NB01 Valid Profile, ConnectorID gt this->connectors.size()
 */
TEST_F(ChargepointTestFixture, ValidateProfile__ConnectorIdGreaterThanConnectorsSize__ReturnsFalse) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};
    auto handler = createSmartChargingHandler();

    int connector_id = INT_MAX;
    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_FALSE(sut);

    // if we have connectors 0,1,2 this->connectors.size() == 3 and a connector_id of 3 is invalid
    connector_id = this->connectors.size();
    sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                    max_charging_profiles_installed, charging_schedule_max_periods,
                                    charging_schedule_allowed_charging_rate_units);
    ASSERT_FALSE(sut);
}

/**
 * NB02 Valid Profile, ConnectorID lt 0
 */
TEST_F(ChargepointTestFixture, ValidateProfile__ValidProfile_NegativeConnectorIdTest__ReturnsFalse) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};
    auto handler = createSmartChargingHandler();

    const int connector_id = -1;
    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_FALSE(sut);
}

/**
 * NB03 profile.stackLevel lt 0
 */
TEST_F(ChargepointTestFixture, ValidateProfile__ValidProfile_ConnectorIdZero__ReturnsFalse) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};
    auto handler = createSmartChargingHandler();

    profile.stackLevel = -1;
    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_FALSE(sut);
}

/**
 * NB04 profile.stackLevel gt this->profile_max_stack_level
 */
TEST_F(ChargepointTestFixture, ValidateProfile__ValidProfile_StackLevelGreaterThanMaxStackLevel__ReturnsFalse) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};
    auto handler = createSmartChargingHandler();

    profile.stackLevel = profile_max_stack_level + 1;
    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_FALSE(sut);
}

/**
 * NB05 profile.chargingProfileKind == Absolute && !profile.chargingSchedule.startSchedule
 */
TEST_F(ChargepointTestFixture, ValidateProfile__ValidProfile_ChargingProfileKindAbsoluteNoStartSchedule__ReturnsFalse) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};
    // Create a SmartChargingHandler where allow_charging_profile_without_start_schedule is set to false
    addConnector(1);
    this->configuration->setAllowChargingProfileWithoutStartSchedule(false);
    auto handler = createSmartChargingHandler();

    profile.chargingProfileKind = ChargingProfileKindType::Absolute;
    profile.chargingSchedule.startSchedule = std::nullopt;
    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_FALSE(sut);
}

/**
 * PB02 Valid Profile No startSchedule & handler allows no startSchedule
 */
TEST_F(ChargepointTestFixture, ValidateProfile__ValidProfile_AllowsNoStartSchedule__ReturnsTrue) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};
    // Create a SmartChargingHandler where allow_charging_profile_without_start_schedule is set to false
    addConnector(1);
    auto handler = createSmartChargingHandler();

    // Configure to have no start schedule
    profile.chargingProfileKind = ChargingProfileKindType::Absolute;
    profile.chargingSchedule.startSchedule = std::nullopt;
    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_TRUE(sut);
}

/**
 * NB06 Number of installed Profiles is > max_charging_profiles_installed
 */
TEST_F(ChargepointTestFixture,
       ValidateProfile__ValidProfile_InstalledProfilesGreaterThanMaxInstalledProfiles__ReturnsFalse) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};
    auto handler = createSmartChargingHandler();

    const int max_charging_profiles_installed = 0;
    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_FALSE(sut);
}

TEST_F(ChargepointTestFixture, ValidateProfile__ValidProfile_AddsNewProfileAtMaxInstalledProfiles__ReturnsFalse) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};

    addConnector(1);
    auto handler = createSmartChargingHandler();

    handler->add_tx_default_profile(profile, connector_id);

    auto profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);
    ASSERT_EQ(1, profiles.size());

    auto new_profile =
        createChargingProfile(2, 0, ChargingProfilePurposeType::TxDefaultProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    bool sut = handler->validate_profile(new_profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_FALSE(sut);
}

TEST_F(ChargepointTestFixture,
       ValidateProfile__ValidProfile_UpdatesInstalledProfileAtMaxInstalledProfiles__ReturnsTrue) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    profile.chargingSchedule.chargingSchedulePeriod = {ChargingSchedulePeriod{0, 16, std::nullopt}};
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};

    addConnector(1);
    auto handler = createSmartChargingHandler();

    handler->add_tx_default_profile(profile, connector_id);

    auto profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);
    ASSERT_EQ(1, profiles.size());

    auto updated_profile = profile;
    updated_profile.chargingSchedule.chargingSchedulePeriod = {ChargingSchedulePeriod{0, 6, std::nullopt}};

    bool sut = handler->validate_profile(updated_profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_TRUE(sut);
}

TEST_F(ChargepointTestFixture,
       ValidateProfile__ValidProfile_ReplacesProfileWithSameStackLevelAtMaxInstalledProfiles__ReturnsTrue) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};

    addConnector(1);
    auto handler = createSmartChargingHandler();

    handler->add_tx_default_profile(profile, connector_id);

    auto profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);
    ASSERT_EQ(1, profiles.size());

    auto new_profile =
        createChargingProfile(2, 1, ChargingProfilePurposeType::TxDefaultProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    bool sut = handler->validate_profile(new_profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_TRUE(sut);
}

class ProfilesAtMaxInstalledTest : public ChargepointTestFixture {
protected:
    static constexpr int MAX_STACK_LEVEL = 5;

    ChargingProfile create_profile(const int id, const int stack_level, const ChargingProfilePurposeType purpose) {
        return createChargingProfile(id, stack_level, purpose, ChargingProfileKindType::Absolute,
                                     RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));
    }

    bool is_valid_at_limit(SmartChargingHandler& handler, ChargingProfile profile, const int connector_id,
                           const int max_profiles_installed) {
        return handler.validate_profile(profile, connector_id, ignore_no_transaction, MAX_STACK_LEVEL,
                                        max_profiles_installed, charging_schedule_max_periods, {ChargingRateUnit::A});
    }
};

TEST_F(ProfilesAtMaxInstalledTest, TxProfileWithSameIdIsAccepted) {
    std::unique_ptr<SmartChargingHandler> handler(createSmartChargingHandler(1));
    handler->add_tx_profile(create_profile(1, 0, ChargingProfilePurposeType::TxProfile), 1);

    EXPECT_TRUE(is_valid_at_limit(*handler, create_profile(1, 0, ChargingProfilePurposeType::TxProfile), 1, 1));
}

TEST_F(ProfilesAtMaxInstalledTest, ChargePointMaxProfileWithSameStackLevelIsAccepted) {
    std::unique_ptr<SmartChargingHandler> handler(createSmartChargingHandler(1));
    handler->add_charge_point_max_profile(create_profile(1, 0, ChargingProfilePurposeType::ChargePointMaxProfile));

    EXPECT_TRUE(
        is_valid_at_limit(*handler, create_profile(2, 0, ChargingProfilePurposeType::ChargePointMaxProfile), 0, 1));
}

TEST_F(ProfilesAtMaxInstalledTest, SameStackLevelAndPurposeOnOtherConnectorIsRejected) {
    std::unique_ptr<SmartChargingHandler> handler(createSmartChargingHandler(2));
    handler->add_tx_default_profile(create_profile(1, 0, ChargingProfilePurposeType::TxDefaultProfile), 1);

    EXPECT_FALSE(is_valid_at_limit(*handler, create_profile(2, 0, ChargingProfilePurposeType::TxDefaultProfile), 2, 1));
}

TEST_F(ProfilesAtMaxInstalledTest, SameStackLevelWithOtherPurposeIsRejected) {
    std::unique_ptr<SmartChargingHandler> handler(createSmartChargingHandler(1));
    handler->add_tx_default_profile(create_profile(1, 0, ChargingProfilePurposeType::TxDefaultProfile), 1);

    EXPECT_FALSE(is_valid_at_limit(*handler, create_profile(2, 0, ChargingProfilePurposeType::TxProfile), 1, 1));
}

TEST_F(ProfilesAtMaxInstalledTest, TxDefaultProfileOnConnector0WithSameStackLevelIsAccepted) {
    std::unique_ptr<SmartChargingHandler> handler(createSmartChargingHandler(2));
    handler->add_tx_default_profile(create_profile(1, 0, ChargingProfilePurposeType::TxDefaultProfile), 0);

    EXPECT_TRUE(is_valid_at_limit(*handler, create_profile(2, 0, ChargingProfilePurposeType::TxDefaultProfile), 0, 2));
}

TEST_F(ProfilesAtMaxInstalledTest, TxDefaultProfileOnConnector0WithSameStackLevelIsAcceptedOnSingleConnector) {
    std::unique_ptr<SmartChargingHandler> handler(createSmartChargingHandler(1));
    handler->add_tx_default_profile(create_profile(1, 0, ChargingProfilePurposeType::TxDefaultProfile), 0);

    EXPECT_TRUE(is_valid_at_limit(*handler, create_profile(2, 0, ChargingProfilePurposeType::TxDefaultProfile), 0, 1));
}

TEST_F(ProfilesAtMaxInstalledTest, TxDefaultProfileOnConnector0WithIdOfProfileOnOneConnectorIsAccepted) {
    std::unique_ptr<SmartChargingHandler> handler(createSmartChargingHandler(2));
    handler->add_tx_default_profile(create_profile(1, 0, ChargingProfilePurposeType::TxDefaultProfile), 1);
    handler->add_tx_default_profile(create_profile(2, 1, ChargingProfilePurposeType::TxDefaultProfile), 2);

    EXPECT_TRUE(is_valid_at_limit(*handler, create_profile(1, 0, ChargingProfilePurposeType::TxDefaultProfile), 0, 2));
}

// 3.13.1: a TxDefaultProfile for one connector replaces the one for connector 0 on that connector
TEST_F(ProfilesAtMaxInstalledTest, TxDefaultProfileWithStackLevelOfProfileOnConnector0IsAccepted) {
    std::unique_ptr<SmartChargingHandler> handler(createSmartChargingHandler(2));
    handler->add_tx_default_profile(create_profile(1, 0, ChargingProfilePurposeType::TxDefaultProfile), 0);

    EXPECT_TRUE(is_valid_at_limit(*handler, create_profile(2, 0, ChargingProfilePurposeType::TxDefaultProfile), 1, 2));
}

/**
 * NB07 Invalid ChargingSchedule
 *
 * Creating a ChargingProfile with a different ChargingRateUnit
 */
TEST_F(ChargepointTestFixture, ValidateProfile__ValidProfile_InvalidChargingSchedule__ReturnsFalse) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    profile.chargingSchedule.chargingSchedulePeriod = std::vector<ChargingSchedulePeriod>{};
    auto handler = createSmartChargingHandler();

    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::W};
    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_FALSE(sut);
}

TEST_F(ChargepointTestFixture, ValidateProfile__PeriodLimitIsInfinity__ReturnsFalse) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    profile.chargingSchedule.chargingSchedulePeriod = {
        ChargingSchedulePeriod{0, std::numeric_limits<float>::infinity(), std::nullopt}};
    auto handler = createSmartChargingHandler();

    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};
    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_FALSE(sut);
}

TEST_F(ChargepointTestFixture, ValidateProfile__MinChargingRateIsInfinity__ReturnsFalse) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    profile.chargingSchedule.chargingSchedulePeriod = {ChargingSchedulePeriod{0, 10.0f, std::nullopt}};
    profile.chargingSchedule.minChargingRate = std::numeric_limits<float>::infinity();
    auto handler = createSmartChargingHandler();

    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};
    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_FALSE(sut);
}

/**
 *  NB08 profile.chargingProfileKind == Recurring && !profile.recurrencyKind
 */
TEST_F(ChargepointTestFixture,
       ValidateProfile__ValidProfile_ChargingProfileKindRecurringNoRecurrencyKind__ReturnsFalse) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};
    auto handler = createSmartChargingHandler();

    profile.chargingProfileKind = ChargingProfileKindType::Recurring;
    profile.recurrencyKind = std::nullopt;
    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_FALSE(sut);
}

/**
 * NB09 profile.chargingProfileKind == Recurring && !profile.chargingSchedule.startSchedule
 */
TEST_F(ChargepointTestFixture,
       ValidateProfile__ValidProfile_ChargingProfileKindRecurringNoStartSchedule__ReturnsFalse) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};
    // Create a SmartChargingHandler where allow_charging_profile_without_start_schedule is set to false
    addConnector(1);
    this->configuration->setAllowChargingProfileWithoutStartSchedule(false);
    auto handler = createSmartChargingHandler();

    profile.chargingProfileKind = ChargingProfileKindType::Recurring;
    profile.chargingSchedule.startSchedule = std::nullopt;
    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_FALSE(sut);
}

/**
 * PB03 Valid Profile No startSchedule & handler allows no startSchedule & profile.chargingProfileKind == Relative
 */
TEST_F(ChargepointTestFixture, ValidateProfile__ValidProfile_NoStartScheduleAllowedRelative__ReturnsTrue) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};

    addConnector(1);
    auto handler = createSmartChargingHandler();

    profile.chargingProfileKind = ChargingProfileKindType::Recurring;
    profile.chargingSchedule.startSchedule = std::nullopt;
    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_TRUE(sut);
}

/**
 * NB10 profile.chargingProfileKind == Recurring && !startSchedule && !allow_charging_profile_without_start_schedule
 */
TEST_F(ChargepointTestFixture, ValidateProfile__RecurringNoStartScheduleNotAllowed__ReturnsFalse) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};

    this->configuration->setAllowChargingProfileWithoutStartSchedule(false);
    auto handler = createSmartChargingHandler();

    profile.chargingProfileKind = ChargingProfileKindType::Recurring;
    profile.chargingSchedule.startSchedule = std::nullopt;
    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_FALSE(sut);
}

/**
 * PB04 Absolute ChargePointMaxProfile Profile with connector id 0
 *
 * Absolute ChargePointMaxProfile Profile need a connector id of 0
 */
TEST_F(ChargepointTestFixture, ValidateProfile__ValidProfile_NotRecurrencyKindConnectorId0__ReturnsTrue) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};
    auto handler = createSmartChargingHandler();

    profile.chargingProfilePurpose = ChargingProfilePurposeType::ChargePointMaxProfile;
    profile.chargingProfileKind = ChargingProfileKindType::Absolute;
    const int connector_id = 0;
    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_TRUE(sut);
}

/**
 * NB11 Absolute ChargePointMaxProfile Profile with connector id not 0
 *
 * ChargePointMaxProfile Profiles where chargingProfileKind == Absolute need a connector id of 0 and not had a
 * ChargingProfileKindType of Relative
 */
TEST_F(ChargepointTestFixture, ValidateProfile__ValidProfile_NotRecurrencyKindConnectorIdNot0__ReturnsFalse) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};
    auto handler = createSmartChargingHandler();

    profile.chargingProfilePurpose = ChargingProfilePurposeType::ChargePointMaxProfile;
    profile.chargingProfileKind = ChargingProfileKindType::Absolute;
    const int connector_id = 1;
    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_FALSE(sut);
}

/**
 * PB05 Absolute TxDefaultProfile
 */
TEST_F(ChargepointTestFixture, ValidateProfile__ValidProfileTxDefaultProfile__ReturnsTrue) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};

    addConnector(1);
    auto handler = createSmartChargingHandler();

    profile.chargingProfilePurpose = ChargingProfilePurposeType::TxDefaultProfile;
    profile.chargingProfileKind = ChargingProfileKindType::Absolute;
    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_TRUE(sut);
}

/**
 * PB06 Absolute TxProfile ignore_no_transaction == true
 */
TEST_F(ChargepointTestFixture, ValidateProfile__AbsoluteTxProfileIgnoreNoTransaction__ReturnsTrue) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};

    addConnector(1);
    auto handler = createSmartChargingHandler();

    profile.chargingProfilePurpose = ChargingProfilePurposeType::TxProfile;
    profile.chargingProfileKind = ChargingProfileKindType::Absolute;
    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_TRUE(sut);
}

/**
 * PB07 Absolute TxProfile && connector transaction != nullptr && transaction_id matches
 */
TEST_F(ChargepointTestFixture, ValidateProfile_AbsoluteTxProfileTransactionIdMatches__ReturnsTrue) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};

    addConnector(1);
    auto handler = createSmartChargingHandler();

    profile.chargingProfilePurpose = ChargingProfilePurposeType::TxProfile;
    profile.chargingProfileKind = ChargingProfileKindType::Absolute;
    profile.transactionId = 1;
    connectors.at(1)->transaction->set_transaction_id(1);
    bool sut = handler->validate_profile(profile, connector_id, false, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_TRUE(sut);
}

/**
 * NB12 Absolute TxProfile connector_id == 0
 */
TEST_F(ChargepointTestFixture, ValidateProfile__AbsoluteTxProfileConnectorId0__ReturnsFalse) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};
    auto handler = createSmartChargingHandler();

    profile.chargingProfileKind = ChargingProfileKindType::Absolute;
    profile.chargingProfilePurpose = ChargingProfilePurposeType::TxProfile;
    const int connector_id = 0;
    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_FALSE(sut);
}

/**
 * NB13 Absolute TxProfile && connector transaction == nullptr && ignore_no_transaction == true
 */

TEST_F(ChargepointTestFixture, ValidateProfile_AbsoluteTxProfileNoActiveTransactionIgnoreNoTransaction__ReturnsFalse) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};

    addConnector(1);
    auto handler = createSmartChargingHandler();

    profile.chargingProfilePurpose = ChargingProfilePurposeType::TxProfile;
    profile.chargingProfileKind = ChargingProfileKindType::Absolute;
    profile.transactionId = 1;
    connectors.at(1)->transaction = nullptr;
    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_FALSE(sut);
}

/**
 * NB14 Absolute TxProfile && connector transactionId doesn't match && ignore_no_transaction == true
 */

TEST_F(ChargepointTestFixture, ValidateProfile_AbsoluteTxProfileTransactionIdNoMatchIgnoreNoTransaction__ReturnsFalse) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};

    addConnector(1);
    auto handler = createSmartChargingHandler();

    profile.chargingProfilePurpose = ChargingProfilePurposeType::TxProfile;
    profile.chargingProfileKind = ChargingProfileKindType::Absolute;
    profile.transactionId = 1;
    bool sut = handler->validate_profile(profile, connector_id, ignore_no_transaction, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_FALSE(sut);
}

/**
 * NB15 Absolute TxProfile && connector transaction == nullptr && ignore_no_transaction == false
 */

TEST_F(ChargepointTestFixture, ValidateProfile_AbsoluteTxProfileNoActiveTransaction__ReturnsFalse) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};

    addConnector(1);
    auto handler = createSmartChargingHandler();

    profile.chargingProfilePurpose = ChargingProfilePurposeType::TxProfile;
    profile.chargingProfileKind = ChargingProfileKindType::Absolute;
    profile.transactionId = 1;
    connectors.at(1)->transaction = nullptr;
    bool sut = handler->validate_profile(profile, connector_id, false, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_FALSE(sut);
}

/**
 * NB16 Absolute TxProfile && connector transactionId doesn't match && ignore_no_transaction == false
 */

TEST_F(ChargepointTestFixture, ValidateProfile_AbsoluteTxProfileTransactionIdNoMatch__ReturnsFalse) {
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};

    addConnector(1);
    auto handler = createSmartChargingHandler();

    profile.chargingProfilePurpose = ChargingProfilePurposeType::TxProfile;
    profile.chargingProfileKind = ChargingProfileKindType::Absolute;
    profile.transactionId = 1;
    bool sut = handler->validate_profile(profile, connector_id, false, profile_max_stack_level,
                                         max_charging_profiles_installed, charging_schedule_max_periods,
                                         charging_schedule_allowed_charging_rate_units);

    ASSERT_FALSE(sut);
}

/**
 *
 * 2. Testing the branches within ClearAllProfilesWithFilter
 *
 */

// FIXME: Should this be ignored. There are no filter parameters.
TEST_F(ChargepointTestFixture, ClearAllProfilesWithFilter__AllOptionalsEmpty__ReturnsFalse) {
    GTEST_SKIP() << "No parameter filter is clearing all profiles";

    const int connector_id_1 = 1;
    addConnector(connector_id_1);

    const int connector_id_2 = 2;
    addConnector(connector_id_2);

    auto handler = createSmartChargingHandler();

    auto profile_1 =
        createChargingProfile(1, 1, ChargingProfilePurposeType::TxProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    auto profile_2 =
        createChargingProfile(2, 2, ChargingProfilePurposeType::TxProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    handler->add_tx_profile(profile_1, connector_id_1);
    handler->add_tx_profile(profile_2, connector_id_2);

    auto profiles_1 = handler->get_valid_profiles(date_start_range, date_end_range, connector_id_1);
    auto profiles_2 = handler->get_valid_profiles(date_start_range, date_end_range, connector_id_2);
    ASSERT_EQ(1, profiles_1.size());
    ASSERT_EQ(1, profiles_2.size());

    // All empty tokens
    bool sut = handler->clear_all_profiles_with_filter(std::nullopt, std::nullopt, std::nullopt, std::nullopt, false);

    profiles_1 = handler->get_valid_profiles(date_start_range, date_end_range, connector_id_1);
    profiles_2 = handler->get_valid_profiles(date_start_range, date_end_range, connector_id_2);
    ASSERT_EQ(0, profiles_1.size());
    ASSERT_EQ(0, profiles_2.size());

    ASSERT_TRUE(sut);
}

TEST_F(ChargepointTestFixture, ClearAllProfilesWithFilter__AllOptionalsEmpty_CheckIdOnly__ReturnsFalse) {
    const int connector_id = 1;
    addConnector(connector_id);

    auto handler = createSmartChargingHandler();

    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));

    handler->add_tx_profile(profile, connector_id);

    // All empty tokens
    bool sut = handler->clear_all_profiles_with_filter(std::nullopt, std::nullopt, std::nullopt, std::nullopt, true);

    ASSERT_FALSE(sut);
}

TEST_F(ChargepointTestFixture, ClearAllProfilesWithFilter__NoProfiles_ProfileId_CheckIdOnly__ReturnsFalse) {
    auto handler = createSmartChargingHandler();

    bool sut = handler->clear_all_profiles_with_filter(1, std::nullopt, std::nullopt, std::nullopt, true);

    ASSERT_FALSE(sut);
}

/**
 * There is an issue open https://github.com/EVerest/libocpp/issues/432 for the below clear_all_profiles_with_filter
 * The current method call will allow for all parameters to be passed in at a single time and then act on all of
 * them. The issue is that a call should either have a profile id and delete that specific profile or any
 * combination of the other three to delete n number of profiles (to a single one if given all three). The logic is
 * exclusionary but the method does not guard against it which can put the system in an odd state.
 */

// 0, 1 and many connectors

// max, default, tx profiles

// profile id only
//  or
//  connector id only

// stacklevel only

// charging profile purpose only

// a mix of them all

// Max

TEST_F(ChargepointTestFixture, ClearAllProfilesWithFilter__Max_OnlyOneMatchingProfileId_CheckIdOnly__ReturnsTrue) {
    const int connector_id = 0;

    auto handler = createSmartChargingHandler();

    auto profile = createMaxChargingProfile(createChargeSchedule(ChargingRateUnit::A));

    handler->add_charge_point_max_profile(profile);

    auto profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);

    ASSERT_EQ(1, profiles.size());

    bool sut = handler->clear_all_profiles_with_filter(1, std::nullopt, std::nullopt, std::nullopt, true);
    profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);
    ASSERT_EQ(0, profiles.size());

    ASSERT_TRUE(sut);
}

TEST_F(ChargepointTestFixture, ClearAllProfilesWithFilter__Max_MatchingProfileId_CheckIdOnly__ReturnsTrue) {
    const int connector_id = 0;

    auto handler = createSmartChargingHandler();

    auto profile_1 = createChargingProfile(1, 1, ChargingProfilePurposeType::ChargePointMaxProfile,
                                           ChargingProfileKindType::Absolute, RecurrencyKindType::Daily,
                                           createChargeSchedule(ChargingRateUnit::A));

    auto profile_2 = createChargingProfile(2, 2, ChargingProfilePurposeType::ChargePointMaxProfile,
                                           ChargingProfileKindType::Absolute, RecurrencyKindType::Daily,
                                           createChargeSchedule(ChargingRateUnit::A));

    handler->add_charge_point_max_profile(profile_1);
    handler->add_charge_point_max_profile(profile_2);

    auto profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);

    ASSERT_EQ(2, profiles.size());

    bool sut = handler->clear_all_profiles_with_filter(1, std::nullopt, std::nullopt, std::nullopt, true);
    profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);

    ASSERT_EQ(1, profiles.size());
    ASSERT_TRUE(sut);
}

TEST_F(ChargepointTestFixture, ClearAllProfilesWithFilter__Max_MultipleNoMatchingProfileId_CheckIdOnly__ReturnsFalse) {
    const int connector_id = 0;

    auto handler = createSmartChargingHandler();

    auto profile_1 = createChargingProfile(1, 1, ChargingProfilePurposeType::ChargePointMaxProfile,
                                           ChargingProfileKindType::Absolute, RecurrencyKindType::Daily,
                                           createChargeSchedule(ChargingRateUnit::A));

    auto profile_2 = createChargingProfile(2, 2, ChargingProfilePurposeType::ChargePointMaxProfile,
                                           ChargingProfileKindType::Absolute, RecurrencyKindType::Daily,
                                           createChargeSchedule(ChargingRateUnit::A));

    handler->add_charge_point_max_profile(profile_1);
    handler->add_charge_point_max_profile(profile_2);

    auto profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);

    ASSERT_EQ(2, profiles.size());

    bool sut = handler->clear_all_profiles_with_filter(3, std::nullopt, std::nullopt, std::nullopt, true);
    profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);

    ASSERT_EQ(2, profiles.size());
    ASSERT_FALSE(sut);
}

// Default

TEST_F(ChargepointTestFixture, ClearAllProfilesWithFilter__Default_OnlyOneMatchingProfileId_CheckIdOnly__ReturnsTrue) {
    const int connector_id = 1;
    addConnector(connector_id);

    auto handler = createSmartChargingHandler();

    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));

    handler->add_tx_default_profile(profile, connector_id);

    auto profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);

    ASSERT_EQ(1, profiles.size());

    bool sut = handler->clear_all_profiles_with_filter(1, std::nullopt, std::nullopt, std::nullopt, true);
    profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);
    ASSERT_EQ(0, profiles.size());

    ASSERT_TRUE(sut);
}

TEST_F(ChargepointTestFixture, ClearAllProfilesWithFilter__Default_MatchingProfileId_CheckIdOnly__ReturnsTrue) {
    const int connector_id = 1;
    addConnector(connector_id);

    auto handler = createSmartChargingHandler();

    auto profile_1 =
        createChargingProfile(1, 1, ChargingProfilePurposeType::TxDefaultProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    auto profile_2 =
        createChargingProfile(2, 2, ChargingProfilePurposeType::TxDefaultProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    handler->add_tx_default_profile(profile_1, connector_id);
    handler->add_tx_default_profile(profile_2, connector_id);

    auto profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);

    ASSERT_EQ(2, profiles.size());

    bool sut = handler->clear_all_profiles_with_filter(1, std::nullopt, std::nullopt, std::nullopt, true);
    profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);

    ASSERT_EQ(1, profiles.size());
    ASSERT_TRUE(sut);
}

TEST_F(ChargepointTestFixture,
       ClearAllProfilesWithFilter__Default_MultipleNoMatchingProfileId_CheckIdOnly__ReturnsFalse) {
    const int connector_id = 1;
    addConnector(connector_id);

    auto handler = createSmartChargingHandler();

    auto profile_1 =
        createChargingProfile(1, 1, ChargingProfilePurposeType::TxDefaultProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    auto profile_2 =
        createChargingProfile(2, 2, ChargingProfilePurposeType::TxDefaultProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    handler->add_tx_default_profile(profile_1, connector_id);
    handler->add_tx_default_profile(profile_2, connector_id);

    auto profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);

    ASSERT_EQ(2, profiles.size());

    bool sut = handler->clear_all_profiles_with_filter(3, std::nullopt, std::nullopt, std::nullopt, true);
    profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);

    ASSERT_EQ(2, profiles.size());
    ASSERT_FALSE(sut);
}

// TX

TEST_F(ChargepointTestFixture, ClearAllProfilesWithFilter__Tx_OnlyOneMatchingProfileId_CheckIdOnly__ReturnsTrue) {
    const int connector_id = 1;
    addConnector(connector_id);

    auto handler = createSmartChargingHandler();

    auto profile = createTxChargingProfile(createChargeSchedule(ChargingRateUnit::A));

    handler->add_tx_profile(profile, connector_id);

    auto profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);

    ASSERT_EQ(1, profiles.size());

    bool sut = handler->clear_all_profiles_with_filter(1, std::nullopt, std::nullopt, std::nullopt, true);
    profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);
    ASSERT_EQ(0, profiles.size());

    ASSERT_TRUE(sut);
}

TEST_F(ChargepointTestFixture, ClearAllProfilesWithFilter__Tx_MatchingProfileId_CheckIdOnly__ReturnsTrue) {
    const int connector_id = 1;
    addConnector(connector_id);

    auto handler = createSmartChargingHandler();

    auto profile_1 =
        createChargingProfile(1, 1, ChargingProfilePurposeType::TxProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    auto profile_2 =
        createChargingProfile(2, 2, ChargingProfilePurposeType::TxProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    handler->add_tx_profile(profile_1, connector_id);
    handler->add_tx_profile(profile_2, connector_id);

    auto profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);

    ASSERT_EQ(2, profiles.size());

    bool sut = handler->clear_all_profiles_with_filter(1, std::nullopt, std::nullopt, std::nullopt, true);
    profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);

    ASSERT_EQ(1, profiles.size());
    ASSERT_TRUE(sut);
}

TEST_F(ChargepointTestFixture, ClearAllProfilesWithFilter__Tx_MultipleNoMatchingProfileId_CheckIdOnly__ReturnsFalse) {
    const int connector_id = 1;
    addConnector(connector_id);

    auto handler = createSmartChargingHandler();

    auto profile_1 =
        createChargingProfile(1, 1, ChargingProfilePurposeType::TxProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    auto profile_2 =
        createChargingProfile(2, 2, ChargingProfilePurposeType::TxProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    handler->add_tx_profile(profile_1, connector_id);
    handler->add_tx_profile(profile_2, connector_id);

    auto profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);

    ASSERT_EQ(2, profiles.size());

    bool sut = handler->clear_all_profiles_with_filter(3, std::nullopt, std::nullopt, std::nullopt, true);
    profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);

    ASSERT_EQ(2, profiles.size());
    ASSERT_FALSE(sut);
}

TEST_F(ChargepointTestFixture, ClearAllProfilesWithFilter__ConnectorId__ReturnsTrue) {
    const int connector_id_1 = 100;
    addConnector(connector_id_1);

    const int connector_id_2 = 200;
    addConnector(connector_id_2);

    auto handler = createSmartChargingHandler();

    auto profile_c1_1 =
        createChargingProfile(1, 1, ChargingProfilePurposeType::TxProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    auto profile_c1_2 =
        createChargingProfile(2, 2, ChargingProfilePurposeType::TxProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    auto profile_c2_3 =
        createChargingProfile(3, 1, ChargingProfilePurposeType::TxProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    auto profile_c2_4 =
        createChargingProfile(4, 2, ChargingProfilePurposeType::TxProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    handler->add_tx_profile(profile_c1_1, connector_id_1);
    handler->add_tx_profile(profile_c1_2, connector_id_1);

    handler->add_tx_profile(profile_c2_3, connector_id_2);
    handler->add_tx_profile(profile_c2_4, connector_id_2);

    auto connector_id_1_profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id_1);
    auto connector_id_2_profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id_2);

    ASSERT_EQ(2, connector_id_1_profiles.size());
    ASSERT_EQ(2, connector_id_2_profiles.size());

    auto check_id_only = false;

    bool sut = handler->clear_all_profiles_with_filter(std::nullopt, connector_id_1, std::nullopt, std::nullopt,
                                                       check_id_only);

    connector_id_1_profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id_1);
    connector_id_2_profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id_2);

    ASSERT_EQ(0, connector_id_1_profiles.size());
    ASSERT_EQ(2, connector_id_2_profiles.size());
    ASSERT_TRUE(sut);
}

// TODO: Needs negative

TEST_F(ChargepointTestFixture, ClearAllProfilesWithFilter__StackLevel__ReturnsTrue) {
    const int connector_id_1 = 100;
    addConnector(connector_id_1);

    const int connector_id_2 = 200;
    addConnector(connector_id_2);

    auto handler = createSmartChargingHandler();

    auto profile_c1_1 =
        createChargingProfile(1, 1, ChargingProfilePurposeType::TxProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    auto profile_c1_2 =
        createChargingProfile(2, 2, ChargingProfilePurposeType::TxProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    auto profile_c2_3 =
        createChargingProfile(3, 1, ChargingProfilePurposeType::TxProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    auto profile_c2_4 =
        createChargingProfile(4, 2, ChargingProfilePurposeType::TxProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    handler->add_tx_profile(profile_c1_1, connector_id_1);
    handler->add_tx_profile(profile_c1_2, connector_id_1);

    handler->add_tx_profile(profile_c2_3, connector_id_2);
    handler->add_tx_profile(profile_c2_4, connector_id_2);

    auto connector_id_1_profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id_1);
    auto connector_id_2_profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id_2);

    ASSERT_EQ(2, connector_id_1_profiles.size());
    ASSERT_EQ(2, connector_id_2_profiles.size());

    auto check_id_only = false;

    bool sut = handler->clear_all_profiles_with_filter(std::nullopt, std::nullopt, 1, std::nullopt, check_id_only);

    connector_id_1_profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id_1);
    connector_id_2_profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id_2);

    ASSERT_EQ(1, connector_id_1_profiles.size());
    ASSERT_EQ(1, connector_id_2_profiles.size());
    ASSERT_TRUE(sut);
}

// TODO: Needs negative

TEST_F(ChargepointTestFixture, ClearAllProfilesWithFilter__ChargingProfilePurposeType__ReturnsTrue) {
    const int connector_id_1 = 100;
    addConnector(connector_id_1);

    const int connector_id_2 = 200;
    addConnector(connector_id_2);

    auto handler = createSmartChargingHandler();

    auto profile_c1_1 =
        createChargingProfile(1, 1, ChargingProfilePurposeType::TxDefaultProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    auto profile_c1_2 =
        createChargingProfile(2, 2, ChargingProfilePurposeType::TxProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    auto profile_c2_3 =
        createChargingProfile(3, 1, ChargingProfilePurposeType::TxDefaultProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    auto profile_c2_4 =
        createChargingProfile(4, 2, ChargingProfilePurposeType::TxProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    handler->add_tx_default_profile(profile_c1_1, connector_id_1);
    handler->add_tx_profile(profile_c1_2, connector_id_1);

    handler->add_tx_default_profile(profile_c2_3, connector_id_2);
    handler->add_tx_profile(profile_c2_4, connector_id_2);

    auto connector_id_1_profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id_1);
    auto connector_id_2_profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id_2);

    ASSERT_EQ(2, connector_id_1_profiles.size());
    ASSERT_EQ(2, connector_id_2_profiles.size());

    auto check_id_only = false;

    bool sut = handler->clear_all_profiles_with_filter(std::nullopt, std::nullopt, std::nullopt,
                                                       ChargingProfilePurposeType::TxDefaultProfile, check_id_only);

    connector_id_1_profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id_1);
    connector_id_2_profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id_2);

    ASSERT_EQ(1, connector_id_1_profiles.size());
    ASSERT_EQ(1, connector_id_2_profiles.size());
    ASSERT_TRUE(sut);
}

// TODO: Needs negative

TEST_F(ChargepointTestFixture,
       ClearAllProfilesWithFilter__ConnectorIdStackLevelChargingProfilePurposeType__ReturnsTrue) {
    const int connector_id_1 = 100;
    addConnector(connector_id_1);

    const int connector_id_2 = 200;
    addConnector(connector_id_2);

    auto handler = createSmartChargingHandler();

    auto profile_c1_1 =
        createChargingProfile(1, 1, ChargingProfilePurposeType::TxDefaultProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    auto profile_c1_2 =
        createChargingProfile(2, 2, ChargingProfilePurposeType::TxProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    auto profile_c2_3 =
        createChargingProfile(3, 1, ChargingProfilePurposeType::TxDefaultProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    auto profile_c2_4 =
        createChargingProfile(4, 2, ChargingProfilePurposeType::TxProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    handler->add_tx_default_profile(profile_c1_1, connector_id_1);
    handler->add_tx_profile(profile_c1_2, connector_id_1);

    handler->add_tx_default_profile(profile_c2_3, connector_id_2);
    handler->add_tx_profile(profile_c2_4, connector_id_2);

    auto connector_id_1_profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id_1);
    auto connector_id_2_profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id_2);

    ASSERT_EQ(2, connector_id_1_profiles.size());
    ASSERT_EQ(2, connector_id_2_profiles.size());

    auto check_id_only = false;

    bool sut = handler->clear_all_profiles_with_filter(std::nullopt, 100, 1,
                                                       ChargingProfilePurposeType::TxDefaultProfile, check_id_only);

    connector_id_1_profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id_1);
    connector_id_2_profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id_2);

    ASSERT_EQ(1, connector_id_1_profiles.size());
    ASSERT_EQ(2, connector_id_2_profiles.size());
    ASSERT_TRUE(sut);
}

/**
 * SmartChargingHandler::add_charge_point_max_profile tests
 */
TEST_F(ChargepointTestFixture, AddChargePointMaxProfile) {
    auto handler = createSmartChargingHandlerWithChargePointMaxProfile();

    auto now = ocpp::DateTime();
    auto valid_profiles = handler->get_valid_profiles(date_start_range, date_end_range, 0);
    ASSERT_EQ(1, valid_profiles.size());
    auto retrieved = valid_profiles[0];

    ASSERT_EQ(ChargingProfilePurposeType::ChargePointMaxProfile, retrieved.chargingProfilePurpose);
    ASSERT_EQ(ChargingProfileKindType::Absolute, retrieved.chargingProfileKind);
}

TEST_F(ChargepointTestFixture, AddTxDefaultProfile_ConnectorId_eq_0) {
    auto handler = createSmartChargingHandler(1);
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};
    bool is_profile_valid = handler->validate_profile(
        profile, connector_id, ignore_no_transaction, profile_max_stack_level, max_charging_profiles_installed,
        charging_schedule_max_periods, charging_schedule_allowed_charging_rate_units);
    ASSERT_TRUE(is_profile_valid);

    const int connector_id = 0;
    handler->add_tx_default_profile(profile, connector_id);
    // While the connector id is 0 when it is added, it is retrieved with a connector id of 1
    // See AddTxDefaultProfile_ConnectorId_eq_0_Retrieved_at_0__NoProfilesReturned for a demonstration of this
    // behavior
    const int retrieved_connector_id = 1;
    auto valid_profiles = handler->get_valid_profiles(date_start_range, date_end_range, retrieved_connector_id);
    auto retrieved = valid_profiles[0];

    ASSERT_EQ(1, valid_profiles.size());
    ASSERT_EQ(ChargingProfileKindType::Absolute, retrieved.chargingProfileKind);
    ASSERT_EQ(ChargingProfilePurposeType::TxDefaultProfile, retrieved.chargingProfilePurpose);
}

TEST_F(ChargepointTestFixture, AddTxDefaultProfile_ConnectorId_eq_0_Retrieved_at_0__NoProfilesReturned) {
    auto handler = createSmartChargingHandler(1);
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};
    bool is_profile_valid = handler->validate_profile(
        profile, connector_id, ignore_no_transaction, profile_max_stack_level, max_charging_profiles_installed,
        charging_schedule_max_periods, charging_schedule_allowed_charging_rate_units);
    ASSERT_TRUE(is_profile_valid);

    const int connector_id = 0;
    handler->add_tx_default_profile(profile, connector_id);
    // When profiles are retrieved with the same connector id of 0, nothing is returned
    // See AddTxDefaultProfile_ConnectorId_eq_0 for a demonstration of how to retrieve the profile
    auto valid_profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);

    ASSERT_EQ(0, valid_profiles.size());
}

/**
 * SmartChargingHandler::add_tx_default_profile test
 */
TEST_F(ChargepointTestFixture, AddTxDefaultProfile__ConnectorId_gt_0) {
    auto handler = createSmartChargingHandlerWithChargePointMaxProfile();
    auto valid_profiles = handler->get_valid_profiles(date_start_range, date_end_range, 0);
    ASSERT_EQ(1, valid_profiles.size());
    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    const std::vector<ChargingRateUnit>& charging_schedule_allowed_charging_rate_units{ChargingRateUnit::A};

    const int connector_id = 2;
    handler->add_tx_default_profile(profile, connector_id);

    valid_profiles = handler->get_valid_profiles(date_start_range, date_end_range, connector_id);
    ASSERT_EQ(2, valid_profiles.size());
    auto chargepoint_max_profile = valid_profiles[0];
    ASSERT_EQ(ChargingProfilePurposeType::ChargePointMaxProfile, chargepoint_max_profile.chargingProfilePurpose);
    ASSERT_EQ(ChargingProfileKindType::Absolute, chargepoint_max_profile.chargingProfileKind);
    auto tx_default_profile = valid_profiles[1];
    ASSERT_EQ(ChargingProfilePurposeType::TxDefaultProfile, tx_default_profile.chargingProfilePurpose);
    ASSERT_EQ(ChargingProfileKindType::Absolute, tx_default_profile.chargingProfileKind);
}

/**
 * SmartChargingHandler test clearing of expired profiles:
 * chargepoint max, tx default and tx based on validTo field
 */
TEST_F(ChargepointTestFixture, ClearingExpiredProfiles) {
    // double check that date and time comparisons work
    ASSERT_GT(date_end_range, date_start_range);
    ASSERT_LT(date_start_range.to_time_point(), date_end_range.to_time_point());

    // create and configure a real database
    auto database_connection = std::make_unique<everest::db::sqlite::Connection>("file::memory:?cache=shared");
    database_connection->open_connection(); // Open connection so memory stays shared
    database_handler = std::make_unique<DatabaseHandler>(std::move(database_connection),
                                                         std::filesystem::path(MIGRATION_FILES_LOCATION_V16), 2);
    database_handler->open_connection();
    addConnector(0);
    addConnector(1);

    // use the handler with access to protected methods
    auto handler = SmartChargingHandlerUTest(connectors, database_handler, *configuration);

    // create some profiles
    auto profile_cpm = createMaxChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    auto profile_txd = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    auto profile_tx = createTxChargingProfile(createChargeSchedule(ChargingRateUnit::A));

    // ensure they have different IDs
    profile_cpm.chargingProfileId = 1;
    profile_txd.chargingProfileId = 2;
    profile_tx.chargingProfileId = 3;

    // add the profiles
    handler.add_charge_point_max_profile(profile_cpm);
    handler.add_tx_default_profile(profile_txd, 0);
    handler.add_tx_profile(profile_tx, 1);

    // check that there are three profiles
    auto valid_profiles = handler.get_valid_profiles(date_start_range, date_end_range, 1);
    auto db_profiles = database_handler->get_charging_profiles();
    EXPECT_EQ(handler.get_number_installed_profiles(), 3);
    EXPECT_EQ(db_profiles.size(), 3);
    EXPECT_EQ(valid_profiles.size(), 3);

    // test clearing at date_start_range (all profiles start after that)
    // no profiles should be deleted
    handler.clear_expired_profiles(date_start_range.to_time_point());
    valid_profiles = handler.get_valid_profiles(date_start_range, date_end_range, 1);
    db_profiles = database_handler->get_charging_profiles();
    EXPECT_EQ(handler.get_number_installed_profiles(), 3);
    EXPECT_EQ(db_profiles.size(), 3);
    EXPECT_EQ(valid_profiles.size(), 3);

    // test clearing at before date_end_range
    // no profiles should be deleted
    handler.clear_expired_profiles(ocpp::DateTime("2024-02-19T00:00:00").to_time_point());
    valid_profiles = handler.get_valid_profiles(date_start_range, date_end_range, 1);
    db_profiles = database_handler->get_charging_profiles();
    EXPECT_EQ(handler.get_number_installed_profiles(), 3);
    EXPECT_EQ(db_profiles.size(), 3);
    EXPECT_EQ(valid_profiles.size(), 3);

    // test clearing at date_end_range
    // no profiles should be deleted
    handler.clear_expired_profiles(date_end_range.to_time_point());
    valid_profiles = handler.get_valid_profiles(date_start_range, date_end_range, 1);
    db_profiles = database_handler->get_charging_profiles();
    EXPECT_EQ(handler.get_number_installed_profiles(), 3);
    EXPECT_EQ(db_profiles.size(), 3);
    EXPECT_EQ(valid_profiles.size(), 3);

    // test clearing after date_end_range
    // all profiles should be deleted
    handler.clear_expired_profiles(ocpp::DateTime("2024-03-19T00:00:01").to_time_point());
    valid_profiles = handler.get_valid_profiles(date_start_range, date_end_range, 1);
    db_profiles = database_handler->get_charging_profiles();
    EXPECT_EQ(handler.get_number_installed_profiles(), 0);
    EXPECT_EQ(db_profiles.size(), 0);
    EXPECT_EQ(valid_profiles.size(), 0);
}

/**
 * SmartChargingHandler test clearing of expired profiles:
 * chargepoint max, tx default and tx absolute profiles with a startTime
 * and duration that have expired
 */
TEST_F(ChargepointTestFixture, ClearingExpiredProfilesStartTime) {
    // create and configure a real database
    auto database_connection = std::make_unique<everest::db::sqlite::Connection>("file::memory:?cache=shared");
    database_connection->open_connection(); // Open connection so memory stays shared
    database_handler = std::make_unique<DatabaseHandler>(std::move(database_connection),
                                                         std::filesystem::path(MIGRATION_FILES_LOCATION_V16), 2);
    database_handler->open_connection();
    addConnector(0);
    addConnector(1);

    // use the handler with access to protected methods
    auto handler = SmartChargingHandlerUTest(connectors, database_handler, *configuration);

    // create some profiles
    ChargingSchedule schedule = {
        ChargingRateUnit::A, // chargingRateUnit
        {{
            0,                                 // startPeriod
            32.0,                              // limit
            std::nullopt                       // numberPhases
        }},                                    // chargingSchedulePeriod
        3600,                                  // duration
        ocpp::DateTime("2024-01-01T00:00:00"), // startSchedule
        std::nullopt,                          // minChargingRate
    };

    ChargingProfile profile_cpm = {
        1,                                                 // chargingProfileId
        31,                                                // stackLevel
        ChargingProfilePurposeType::ChargePointMaxProfile, // chargingProfilePurpose
        ChargingProfileKindType::Absolute,                 // chargingProfileKind
        schedule,                                          // chargingSchedule
        std::nullopt,                                      // transactionId
        std::nullopt,                                      // recurrencyKind
        std::nullopt,                                      // validFrom
        std::nullopt,                                      // validTo
    };

    ChargingProfile profile_txd = {
        2,                                            // chargingProfileId
        32,                                           // stackLevel
        ChargingProfilePurposeType::TxDefaultProfile, // chargingProfilePurpose
        ChargingProfileKindType::Absolute,            // chargingProfileKind
        schedule,                                     // chargingSchedule
        std::nullopt,                                 // transactionId
        std::nullopt,                                 // recurrencyKind
        std::nullopt,                                 // validFrom
        std::nullopt,                                 // validTo
    };

    ChargingProfile profile_tx = {
        3,                                     // chargingProfileId
        33,                                    // stackLevel
        ChargingProfilePurposeType::TxProfile, // chargingProfilePurpose
        ChargingProfileKindType::Absolute,     // chargingProfileKind
        schedule,                              // chargingSchedule
        std::nullopt,                          // transactionId
        std::nullopt,                          // recurrencyKind
        std::nullopt,                          // validFrom
        std::nullopt,                          // validTo
    };

    // add the profiles
    handler.add_charge_point_max_profile(profile_cpm);
    handler.add_tx_default_profile(profile_txd, 0);
    handler.add_tx_profile(profile_tx, 1);

    // check that there are three profiles
    auto valid_profiles = handler.get_valid_profiles(date_start_range, date_end_range, 1);
    auto db_profiles = database_handler->get_charging_profiles();
    EXPECT_EQ(handler.get_number_installed_profiles(), 3);
    EXPECT_EQ(db_profiles.size(), 3);
    EXPECT_EQ(valid_profiles.size(), 3);

    // test clearing at date_start_range (all profiles start after that)
    // no profiles should be deleted
    handler.clear_expired_profiles(date_start_range.to_time_point());
    valid_profiles = handler.get_valid_profiles(date_start_range, date_end_range, 1);
    db_profiles = database_handler->get_charging_profiles();
    EXPECT_EQ(handler.get_number_installed_profiles(), 3);
    EXPECT_EQ(db_profiles.size(), 3);
    EXPECT_EQ(valid_profiles.size(), 3);

    // test clearing at before date_end_range
    // no profiles should be deleted
    handler.clear_expired_profiles(ocpp::DateTime("2024-01-01T00:30:00").to_time_point());
    valid_profiles = handler.get_valid_profiles(date_start_range, date_end_range, 1);
    db_profiles = database_handler->get_charging_profiles();
    EXPECT_EQ(handler.get_number_installed_profiles(), 3);
    EXPECT_EQ(db_profiles.size(), 3);
    EXPECT_EQ(valid_profiles.size(), 3);

    // test clearing at date_end_range
    // no profiles should be deleted
    handler.clear_expired_profiles(ocpp::DateTime("2024-01-01T01:00:00").to_time_point());
    valid_profiles = handler.get_valid_profiles(date_start_range, date_end_range, 1);
    db_profiles = database_handler->get_charging_profiles();
    EXPECT_EQ(handler.get_number_installed_profiles(), 3);
    EXPECT_EQ(db_profiles.size(), 3);
    EXPECT_EQ(valid_profiles.size(), 3);

    // test clearing after date_end_range
    // all profiles should be deleted
    handler.clear_expired_profiles(ocpp::DateTime("2024-01-01T01:00:01").to_time_point());
    valid_profiles = handler.get_valid_profiles(date_start_range, date_end_range, 1);
    db_profiles = database_handler->get_charging_profiles();
    EXPECT_EQ(handler.get_number_installed_profiles(), 0);
    EXPECT_EQ(db_profiles.size(), 0);
    EXPECT_EQ(valid_profiles.size(), 0);
}

/*
 * ClearAllProfilesWithFilter tests for connectorId=0 scoping (OCPP 1.6 ClearChargingProfile).
 *
 * SetChargingProfile(connectorId=0, TxDefaultProfile) stores one DB row at CONNECTOR_ID=0 and
 * fan-outs in-memory copies onto every physical connector (1..N). ClearChargingProfile with
 * connectorId=0 must remove both: the DB row and every fan-out copy. These tests use a real
 * in-memory SQLite DatabaseHandler so DB↔memory consistency is actually exercised.
 */

TEST_F(ChargepointTestFixture, ClearAllProfilesWithFilter__ConnectorId0_RemovesFannedOutTxDefault__ReturnsTrue) {
    auto handler = createSmartChargingHandlerWithRealDb(2);

    auto profile = createChargingProfile(createChargeSchedule(ChargingRateUnit::A));
    handler->add_tx_default_profile(profile, 0);

    // Fan-out invariant: every physical connector sees the profile; one row in the DB.
    ASSERT_EQ(1, handler->get_valid_profiles(date_start_range, date_end_range, 1).size());
    ASSERT_EQ(1, handler->get_valid_profiles(date_start_range, date_end_range, 2).size());
    ASSERT_EQ(1, database_handler->get_charging_profiles().size());

    const bool sut = handler->clear_all_profiles_with_filter(std::nullopt, 0, std::nullopt, std::nullopt, false);

    ASSERT_TRUE(sut);
    ASSERT_EQ(0, handler->get_valid_profiles(date_start_range, date_end_range, 1).size());
    ASSERT_EQ(0, handler->get_valid_profiles(date_start_range, date_end_range, 2).size());
    ASSERT_EQ(0, database_handler->get_charging_profiles().size());
}

TEST_F(ChargepointTestFixture, ClearAllProfilesWithFilter__ConnectorId0_StackLevelFilter__ReturnsTrue) {
    auto handler = createSmartChargingHandlerWithRealDb(2);

    auto profile_stack1 =
        createChargingProfile(10, 1, ChargingProfilePurposeType::TxDefaultProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));
    auto profile_stack2 =
        createChargingProfile(20, 2, ChargingProfilePurposeType::TxDefaultProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    handler->add_tx_default_profile(profile_stack1, 0);
    handler->add_tx_default_profile(profile_stack2, 0);

    ASSERT_EQ(2, handler->get_valid_profiles(date_start_range, date_end_range, 1).size());
    ASSERT_EQ(2, handler->get_valid_profiles(date_start_range, date_end_range, 2).size());
    ASSERT_EQ(2, database_handler->get_charging_profiles().size());

    const bool sut = handler->clear_all_profiles_with_filter(std::nullopt, 0, 1, std::nullopt, false);

    ASSERT_TRUE(sut);
    // Only stack=1 cleared; stack=2 survives on every connector and in the DB.
    auto remaining_c1 = handler->get_valid_profiles(date_start_range, date_end_range, 1);
    auto remaining_c2 = handler->get_valid_profiles(date_start_range, date_end_range, 2);
    ASSERT_EQ(1, remaining_c1.size());
    ASSERT_EQ(1, remaining_c2.size());
    ASSERT_EQ(20, remaining_c1[0].chargingProfileId);
    ASSERT_EQ(20, remaining_c2[0].chargingProfileId);
    auto db_remaining = database_handler->get_charging_profiles();
    ASSERT_EQ(1, db_remaining.size());
    ASSERT_EQ(20, db_remaining[0].chargingProfileId);
}

TEST_F(ChargepointTestFixture, ClearAllProfilesWithFilter__ConnectorId0_PurposeFilter__ReturnsTrue) {
    auto handler = createSmartChargingHandlerWithRealDb(2);

    auto cp_max = createChargingProfile(1, 1, ChargingProfilePurposeType::ChargePointMaxProfile,
                                        ChargingProfileKindType::Absolute, RecurrencyKindType::Daily,
                                        createChargeSchedule(ChargingRateUnit::A));
    auto tx_default =
        createChargingProfile(2, 1, ChargingProfilePurposeType::TxDefaultProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    handler->add_charge_point_max_profile(cp_max);
    handler->add_tx_default_profile(tx_default, 0);
    ASSERT_EQ(2, database_handler->get_charging_profiles().size());

    const bool sut = handler->clear_all_profiles_with_filter(std::nullopt, 0, std::nullopt,
                                                             ChargingProfilePurposeType::TxDefaultProfile, false);

    ASSERT_TRUE(sut);
    // TxDefault gone from every connector and the DB. CPMax remains in both.
    auto remaining = handler->get_valid_profiles(date_start_range, date_end_range, 1);
    ASSERT_EQ(1, remaining.size());
    ASSERT_EQ(ChargingProfilePurposeType::ChargePointMaxProfile, remaining[0].chargingProfilePurpose);
    auto db_remaining = database_handler->get_charging_profiles();
    ASSERT_EQ(1, db_remaining.size());
    ASSERT_EQ(1, db_remaining[0].chargingProfileId);
}

TEST_F(ChargepointTestFixture, ClearAllProfilesWithFilter__ConnectorId0_AllProfileTypes__ReturnsTrue) {
    auto handler = createSmartChargingHandlerWithRealDb(2);

    auto cp_max = createChargingProfile(1, 1, ChargingProfilePurposeType::ChargePointMaxProfile,
                                        ChargingProfileKindType::Absolute, RecurrencyKindType::Daily,
                                        createChargeSchedule(ChargingRateUnit::A));
    auto tx_default =
        createChargingProfile(2, 1, ChargingProfilePurposeType::TxDefaultProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));

    handler->add_charge_point_max_profile(cp_max);
    handler->add_tx_default_profile(tx_default, 0);
    ASSERT_EQ(2, database_handler->get_charging_profiles().size());

    const bool sut = handler->clear_all_profiles_with_filter(std::nullopt, 0, std::nullopt, std::nullopt, false);

    ASSERT_TRUE(sut);
    ASSERT_EQ(0, handler->get_valid_profiles(date_start_range, date_end_range, 1).size());
    ASSERT_EQ(0, handler->get_valid_profiles(date_start_range, date_end_range, 2).size());
    ASSERT_EQ(0, database_handler->get_charging_profiles().size());
}

TEST_F(ChargepointTestFixture, ClearAllProfilesWithFilter__ConnectorIdN_LeavesConnector0Profiles__Unaffected) {
    auto handler = createSmartChargingHandlerWithRealDb(2);

    auto profile_at_0 =
        createChargingProfile(10, 1, ChargingProfilePurposeType::TxDefaultProfile, ChargingProfileKindType::Absolute,
                              RecurrencyKindType::Daily, createChargeSchedule(ChargingRateUnit::A));
    handler->add_tx_default_profile(profile_at_0, 0);

    // Regression guard: clearing at connectorId=2 must NOT wipe connector 1's fan-out copy.
    // Note: the pre-existing clear_profiles helper deletes the DB row by profile id when it
    // erases the in-memory copy on connector 2, even though the row's CONNECTOR_ID is 0 —
    // this asymmetry is out of scope for the connector=0 fix.
    const bool sut = handler->clear_all_profiles_with_filter(std::nullopt, 2, std::nullopt, std::nullopt, false);

    ASSERT_TRUE(sut);
    ASSERT_EQ(1, handler->get_valid_profiles(date_start_range, date_end_range, 1).size());
    ASSERT_EQ(0, handler->get_valid_profiles(date_start_range, date_end_range, 2).size());
}

TEST_F(ChargepointTestFixture, ClearAllProfilesWithFilter__ConnectorId0_NoProfiles__ReturnsFalse) {
    auto handler = createSmartChargingHandlerWithRealDb(2);

    const bool sut = handler->clear_all_profiles_with_filter(std::nullopt, 0, std::nullopt, std::nullopt, false);
    ASSERT_FALSE(sut);
    ASSERT_EQ(0, database_handler->get_charging_profiles().size());
}

} // namespace v16
} // namespace ocpp
