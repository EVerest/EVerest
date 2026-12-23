// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "component_state_manager_mock.hpp"
#include "device_model_test_helper.hpp"

#include <ocpp/v2/ctrlr_component_variables.hpp>
#include <ocpp/v2/database_handler.hpp>
#include <ocpp/v2/device_model.hpp>
#include <ocpp/v2/evse.hpp>

using namespace ocpp;
using namespace ocpp::v2;

namespace {

constexpr std::int32_t EVSE_ID = 1;
const std::string TRANSACTION_ID = "restored-transaction";
// Not the in-memory database of the device model test helper
const std::string DATABASE_PATH = "file:evse_restored_transaction_test?mode=memory&cache=shared";

/// \brief Tests for transactions that were restored from the database after a restart (OCPP 2.1 E17)
class EvseRestoredTransactionTest : public ::testing::Test {
protected:
    // Keeps the shared in-memory database alive while the database handler closes and opens its connection
    std::unique_ptr<everest::db::sqlite::Connection> keep_alive_connection;
    DeviceModelTestHelper device_model_test_helper;
    DeviceModel* device_model;
    std::shared_ptr<DatabaseHandler> database_handler;
    std::shared_ptr<testing::NiceMock<ComponentStateManagerMock>> component_state_manager;

    EvseRestoredTransactionTest() :
        keep_alive_connection(open_keep_alive_connection()),
        device_model(device_model_test_helper.get_device_model()),
        database_handler(
            std::make_shared<DatabaseHandler>(std::make_unique<everest::db::sqlite::Connection>(DATABASE_PATH),
                                              std::filesystem::path(MIGRATION_FILES_LOCATION_V2))),
        component_state_manager(std::make_shared<testing::NiceMock<ComponentStateManagerMock>>()) {
        this->database_handler->open_connection();
    }

    static std::unique_ptr<everest::db::sqlite::Connection> open_keep_alive_connection() {
        auto connection = std::make_unique<everest::db::sqlite::Connection>(DATABASE_PATH);
        EXPECT_TRUE(connection->open_connection());
        return connection;
    }

    /// \brief Sets TxCtrlr.ResumptionTimeout, which the default configuration leaves absent
    void set_resumption_timeout(const std::string& value) {
        const auto& cv = ControllerComponentVariables::TxResumptionTimeout;
        ASSERT_EQ(this->device_model->set_value(cv.component, cv.variable.value(), AttributeEnum::Actual, value, "test",
                                                true),
                  SetVariableStatusEnum::Accepted);
    }

    /// \brief Persists a transaction on EVSE_ID, as it was before the restart
    void insert_transaction(const ChargingStateEnum charging_state) {
        EnhancedTransaction transaction(*this->database_handler, true);
        transaction.transactionId = TRANSACTION_ID;
        transaction.connector_id = 1;
        transaction.start_time = DateTime{"2026-12-14T08:00:00Z"};
        transaction.seq_no = 3;
        transaction.chargingState = charging_state;
        this->database_handler->transaction_insert(transaction, EVSE_ID);
    }

    /// \brief Creates the EVSE as after a restart, which restores the persisted transaction
    std::unique_ptr<Evse> create_evse() {
        return std::make_unique<Evse>(
            EVSE_ID, 1, *this->device_model, this->database_handler, this->component_state_manager,
            [](const MeterValue& /*meter_value*/, EnhancedTransaction& /*transaction*/) {},
            [](std::int32_t /*evse_id*/) {});
    }
};

} // namespace

TEST_F(EvseRestoredTransactionTest, PersistedTransactionIsRestoredButNotResumed) {
    set_resumption_timeout("60");
    insert_transaction(ChargingStateEnum::Charging);

    const auto evse = create_evse();

    ASSERT_TRUE(evse->has_active_transaction());
    EXPECT_TRUE(evse->get_transaction()->restored);
    EXPECT_EQ(evse->get_transaction()->transactionId.get(), TRANSACTION_ID);
}

TEST_F(EvseRestoredTransactionTest, ResumeRestoredTransactionPersistsChargingState) {
    set_resumption_timeout("60");
    insert_transaction(ChargingStateEnum::Charging);
    const auto evse = create_evse();

    EXPECT_TRUE(evse->resume_transaction(ChargingStateEnum::SuspendedEVSE));

    ASSERT_TRUE(evse->has_active_transaction());
    EXPECT_FALSE(evse->get_transaction()->restored);
    EXPECT_EQ(evse->get_transaction()->chargingState, ChargingStateEnum::SuspendedEVSE);
    // A second restart restores the transaction in the resumed state
    const auto persisted = this->database_handler->transaction_get(EVSE_ID);
    ASSERT_NE(persisted, nullptr);
    EXPECT_EQ(persisted->chargingState, ChargingStateEnum::SuspendedEVSE);
}

TEST_F(EvseRestoredTransactionTest, ResumedTransactionCanNotBeResumedAgain) {
    set_resumption_timeout("60");
    insert_transaction(ChargingStateEnum::Charging);
    const auto evse = create_evse();

    EXPECT_TRUE(evse->resume_transaction(ChargingStateEnum::Charging));
    EXPECT_FALSE(evse->resume_transaction(ChargingStateEnum::Charging));
}

TEST_F(EvseRestoredTransactionTest, ResumeWithoutRestoredTransactionFails) {
    set_resumption_timeout("60");
    const auto evse = create_evse();

    EXPECT_FALSE(evse->has_active_transaction());
    EXPECT_FALSE(evse->resume_transaction(ChargingStateEnum::Charging));
}

// A transaction that may not be resumed is still restored, so that it can be ended (E17.FR.20, E17.FR.21)
TEST_F(EvseRestoredTransactionTest, TransactionIsRestoredWithoutResumptionTimeout) {
    insert_transaction(ChargingStateEnum::Charging);

    const auto evse = create_evse();

    ASSERT_TRUE(evse->has_active_transaction());
    EXPECT_TRUE(evse->get_transaction()->restored);
    EXPECT_EQ(evse->get_transaction()->transactionId.get(), TRANSACTION_ID);
}

TEST_F(EvseRestoredTransactionTest, ResumptionTimeoutOfZeroRestoresTheTransaction) {
    set_resumption_timeout("0");
    insert_transaction(ChargingStateEnum::Charging);

    const auto evse = create_evse();

    ASSERT_TRUE(evse->has_active_transaction());
    EXPECT_TRUE(evse->get_transaction()->restored);
}

// Stored, so it can be ended after an unexpected restart even if it may not be resumed (E17.FR.20, E17.FR.21)
TEST_F(EvseRestoredTransactionTest, NewTransactionIsStoredWithoutResumptionTimeout) {
    const auto evse = create_evse();

    evse->open_transaction("new-transaction", 1, DateTime(), MeterValue{}, std::nullopt, std::nullopt, std::nullopt,
                           ChargingStateEnum::EVConnected);

    EXPECT_TRUE(evse->get_transaction()->is_stored());
    const auto persisted = this->database_handler->transaction_get(EVSE_ID);
    ASSERT_NE(persisted, nullptr);
    EXPECT_EQ(persisted->transactionId.get(), "new-transaction");
}

TEST_F(EvseRestoredTransactionTest, ReleasedTransactionIsNotRestored) {
    insert_transaction(ChargingStateEnum::Charging);
    create_evse()->release_transaction();

    EXPECT_FALSE(create_evse()->has_active_transaction());
}

// Otherwise it would be ended a second time after the next restart
TEST_F(EvseRestoredTransactionTest, ReleasedTransactionIsDeletedIfItsMeterValuesCanNotBeCleared) {
    insert_transaction(ChargingStateEnum::Charging);
    const auto evse = create_evse();
    ASSERT_TRUE(this->keep_alive_connection->execute_statement("DROP TABLE METER_VALUES"));

    evse->release_transaction();

    EXPECT_EQ(this->database_handler->transaction_get(EVSE_ID), nullptr);
}

TEST_F(EvseRestoredTransactionTest, NewTransactionReplacesTheStoredOne) {
    const auto evse = create_evse();
    insert_transaction(ChargingStateEnum::Charging);

    evse->open_transaction("new-transaction", 1, DateTime(), MeterValue{}, std::nullopt, std::nullopt, std::nullopt,
                           ChargingStateEnum::EVConnected);

    const auto persisted = this->database_handler->transaction_get(EVSE_ID);
    ASSERT_NE(persisted, nullptr);
    EXPECT_EQ(persisted->transactionId.get(), "new-transaction");
}

TEST_F(EvseRestoredTransactionTest, TransactionContinuesIfItCanNotBeStored) {
    const auto evse = create_evse();
    ASSERT_TRUE(this->keep_alive_connection->execute_statement("DROP TABLE TRANSACTIONS"));

    EXPECT_NO_THROW(evse->open_transaction("new-transaction", 1, DateTime(), MeterValue{}, std::nullopt, std::nullopt,
                                           std::nullopt, ChargingStateEnum::EVConnected));

    ASSERT_TRUE(evse->has_active_transaction());
    EXPECT_FALSE(evse->get_transaction()->is_stored());
}
