// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#ifndef DATABASE_STUB_HPP
#define DATABASE_STUB_HPP

#include <gtest/gtest.h>

#include <chrono>

#include <test_temp_paths.hpp>

#include <ocpp/v16/charge_point_configuration.hpp>
#include <ocpp/v16/connector.hpp>
#include <ocpp/v16/database_handler.hpp>
#include <ocpp/v16/smart_charging.hpp>

namespace stubs {

using namespace ocpp::v16;
using namespace ocpp;
namespace fs = std::filesystem;
using json = nlohmann::json;
using namespace std::chrono;
using namespace everest::db::sqlite;

// ----------------------------------------------------------------------------
// provide access to the SQLite database handle
struct DatabaseHandlerTest : public DatabaseHandler {
    using DatabaseHandler::DatabaseHandler;
};

struct SQLiteStatementTest : public StatementInterface {
    virtual int changes() override {
        return 0;
    }
    virtual int step() override {
        return SQLITE_DONE;
    }
    virtual int reset() override {
        return 0;
    }
    virtual int bind_text(const int idx, const std::string& val,
                          SQLiteString lifetime = SQLiteString::Static) override {
        return 0;
    }
    virtual int bind_text(const std::string& param, const std::string& val,
                          SQLiteString lifetime = SQLiteString::Static) override {
        return 0;
    }
    virtual int bind_int(const int idx, const int val) override {
        return 0;
    }
    virtual int bind_int(const std::string& param, const int val) override {
        return 0;
    }
    virtual int bind_int64(const int idx, const std::int64_t val) override {
        return 0;
    }
    virtual int bind_int64(const std::string& param, const std::int64_t val) override {
        return 0;
    }
    virtual int bind_double(const int idx, const double val) override {
        return 0;
    }
    virtual int bind_double(const std::string& param, const double val) override {
        return 0;
    }
    virtual int bind_null(const int idx) override {
        return 0;
    }
    virtual int bind_null(const std::string& param) override {
        return 0;
    }
    virtual int bind_datetime(const int idx, const std::chrono::system_clock::time_point& val) override {
        return 0;
    }
    virtual int bind_datetime(const std::string& param, const std::chrono::system_clock::time_point& val) override {
        return 0;
    }
    virtual int get_number_of_rows() override {
        return 0;
    }
    virtual int column_type(const int idx) override {
        return SQLITE_INTEGER;
    }
    virtual std::string column_text(const int idx) override {
        return std::string();
    }
    virtual std::optional<std::string> column_text_nullable(const int idx) override {
        return std::nullopt;
    }
    virtual int column_int(const int idx) override {
        return 0;
    }
    virtual std::int64_t column_int64(const int idx) override {
        return 0;
    }
    virtual double column_double(const int idx) override {
        return 0.0;
    }
    virtual std::chrono::system_clock::time_point column_datetime(const int idx) override {
        return std::chrono::system_clock::time_point{};
    }
    virtual SqliteVariant column_variant(const std::string& name) override {
        return 0;
    }
};

struct DatabaseConnectionTest : public ConnectionInterface {
    virtual bool open_connection() override {
        return true;
    }
    virtual bool close_connection() override {
        return true;
    }
    virtual std::unique_ptr<TransactionInterface> begin_transaction() override {
        return std::unique_ptr<TransactionInterface>{};
    }
    virtual std::unique_ptr<TransactionInterface> begin_transaction_with_enforced_fkeys() override {
        return std::unique_ptr<TransactionInterface>{};
    }
    virtual std::unique_ptr<TransactionInterface> begin_transaction_with_deferred_fkeys() override {
        return std::unique_ptr<TransactionInterface>{};
    }
    virtual std::unique_ptr<TransactionInterface> begin_transaction_with_disabled_fkeys() override {
        return std::unique_ptr<TransactionInterface>{};
    }
    virtual bool commit_transaction() {
        return true;
    }
    virtual bool rollback_transaction() {
        return true;
    }
    virtual bool execute_statement(const std::string& statement) override {
        return true;
    }
    virtual std::unique_ptr<StatementInterface> new_statement(const std::string& sql) override {
        return std::make_unique<SQLiteStatementTest>();
    }
    virtual const char* get_error_message() override {
        return "";
    }
    virtual bool clear_table(const std::string& table) override {
        return true;
    }
    virtual std::int64_t get_last_inserted_rowid() override {
        return 1;
    }
    virtual void set_user_version(std::uint32_t version) override {
    }
    virtual std::uint32_t get_user_version() override {
        return 0;
    }
};

class DbTestBase : public testing::Test {
protected:
    const std::string chargepoint_id = "12345678";
    const fs::path init_script_path = "./core_migrations";
    const fs::path db_filename = libocpp_test::unique_temp_path("ocpp16_" + chargepoint_id, ".db");

    std::map<std::int32_t, std::shared_ptr<Connector>> connectors;
    std::shared_ptr<stubs::DatabaseHandlerTest> database_handler;
    std::unique_ptr<ConnectionInterface> database_interface;
    std::unique_ptr<ChargePointConfiguration> configuration;

    void add_connectors(unsigned int n) {
        for (unsigned int i = 0; i <= n; i++) {
            if (connectors[i] == nullptr) {
                // create connector
                connectors[i] = std::make_shared<Connector>(i);
            } else {
                // reset connector
                connectors[i] = nullptr;
                connectors[i] = std::make_shared<Connector>(i);
            }
        }
    }

    void SetUp() override {
        database_interface = std::make_unique<stubs::DatabaseConnectionTest>();
        database_handler =
            std::make_shared<stubs::DatabaseHandlerTest>(std::move(database_interface), init_script_path, 1);
        std::ifstream ifs(CONFIG_FILE_LOCATION_V16);
        const std::string config_file((std::istreambuf_iterator<char>(ifs)), (std::istreambuf_iterator<char>()));
        configuration =
            std::make_unique<ChargePointConfiguration>(config_file, CONFIG_DIR_V16, USER_CONFIG_FILE_LOCATION_V16);
    }

    void TearDown() override {
        std::filesystem::remove(db_filename);
        connectors.clear();
    }
};

} // namespace stubs

#endif // DATABASE_STUB_HPP
