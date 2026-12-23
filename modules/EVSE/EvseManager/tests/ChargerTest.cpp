// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "generated/types/evse_manager.hpp"
#include <gtest/gtest.h>

#include <Charger.hpp>
#include <algorithm>
#include <everest/helpers/helpers.hpp>
#include <future>
#include <memory>
#include <optional>
#include <thread>
#include <utils/date.hpp>

#include "StoreAdapterStub.hpp"

namespace module {
std::vector<std::string> observed_cp_state_commands;
int connector_lock_confirmation_timeouts_raised{0};
int connector_lock_confirmation_timeouts_cleared{0};
int observed_overcurrent_raises{0};
int observed_overcurrent_clears{0};
} // namespace module

namespace {
using namespace module;
using namespace types::evse_manager;

// ----------------------------------------------------------------------------
// test classes

// class that provides access to internal state from the Charger class
struct ChargerDerived : public Charger {
    using Charger::arm_resume_deadline;
    using Charger::Charger;
    using Charger::check_resume_deadline;
    using Charger::draw_random_delay;
    using Charger::finish_unresumed_transaction;
    using Charger::get_config_context;
    using Charger::get_enable_disable_source_table;
    using Charger::get_hlc_use_5percent_current_session;
    using Charger::get_internal_context;
    using Charger::get_shared_context;
    using Charger::process_event;
    using Charger::run_state_machine;
    using Charger::start_transaction;
    using Charger::stop_transaction;
    using Charger::take_unresumed_transaction;
    using Charger::update_last_alive;

    // updated when a non-zero connector is used to enable_disable()
    constexpr const auto& connector_enabled() {
        return get_shared_context().connector_enabled;
    }

    constexpr const auto& current_state() {
        return get_shared_context().current_state;
    }

    constexpr void current_state(EvseState state) {
        get_shared_context().current_state = state;
    }

    constexpr const auto& flag_disable_requested() {
        return get_shared_context().flag_disable_requested;
    }
};

// class that creates a consistent starting state for tests
struct ChargerTest : public testing::Test {
    // charger requirements
    std::unique_ptr<IECStateMachine> charger_bsp;
    std::unique_ptr<ErrorHandling> charger_error_handling;
    std::vector<std::unique_ptr<powermeterIntf>> charger_powermeter_billing;
    std::vector<std::unique_ptr<kvsIntf>> charger_kvs;
    std::unique_ptr<PersistentStore> charger_store;

    // error handling requirements
    std::unique_ptr<evse_board_supportIntf> error_handler_bsp;
    std::vector<std::unique_ptr<ISO15118_chargerIntf>> error_handler_hlc;
    std::vector<std::unique_ptr<connector_lockIntf>> error_handler_connector_lock;
    std::vector<std::unique_ptr<ac_rcdIntf>> error_handler_ac_rcd;
    std::unique_ptr<evse_managerImplBase> error_handler_evse;
    std::vector<std::unique_ptr<isolation_monitorIntf>> error_handler_imd;
    std::vector<std::unique_ptr<power_supply_DCIntf>> error_handler_powersupply;
    std::vector<std::unique_ptr<powermeterIntf>> error_handler_powermeter;
    std::vector<std::unique_ptr<slacIntf>> error_handler_slac;
    std::vector<std::unique_ptr<over_voltage_monitorIntf>> error_handler_over_voltage_monitor;

    std::unique_ptr<ChargerDerived> charger;

    ChargerTest() :
        charger_error_handling(std::make_unique<ErrorHandling>(
            error_handler_bsp, error_handler_hlc, error_handler_connector_lock, error_handler_ac_rcd,
            error_handler_evse, error_handler_imd, error_handler_powersupply, error_handler_powermeter,
            error_handler_slac, error_handler_over_voltage_monitor, false)) {
    }

    void SetUp() override {
        reset_last_event();
        observed_cp_state_commands.clear();
        if (not charger_store) {
            charger_store = std::make_unique<PersistentStore>(charger_kvs, "EVSETEST", "boot-test");
        }
        charger = std::make_unique<ChargerDerived>(
            charger_bsp, charger_error_handling, charger_powermeter_billing, charger_store,
            types::evse_board_support::Connector_type::IEC62196Type2Socket, "EVSETEST");
        charger->signal_simple_event.connect(&ChargerTest::session_event, this);
    }

    void TearDown() override {
        charger.reset(nullptr);
    }

    void session_event(SessionEventEnum event) {
        last_event = event;
    }

    static constexpr SessionEventEnum default_event{SessionEventEnum::SessionFinished};
    static constexpr EnableDisableSource default_source{Enable_source::Unspecified, Enable_state::Unassigned, 10000};

    SessionEventEnum last_event{default_event};

    constexpr void reset_last_event() {
        last_event = default_event;
    }
};

// ----------------------------------------------------------------------------
// tests for enable_disable()
// interesting variables:
// - enable_disable_source_table        (not directly available)
// - shared_context.connector_enabled - charger->connector_enabled()
// - shared_context.current_state     - charger->current_state()
// - signal_simple_event              - last_event

TEST_F(ChargerTest, EnableDisableSourceInit) {
    // check the default values on startup
    // this is the starting point for all tests
    const auto last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, default_source);
    EXPECT_EQ(last_event, default_event);
    EXPECT_TRUE(charger->connector_enabled());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);
}

TEST_F(ChargerTest, EnableDisableSourceInitPlusStateEnabled) {
    charger->current_state(Charger::EvseState::Idle);

    // check the default values on startup
    // this is the starting point for all tests
    auto last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, default_source);
    EXPECT_EQ(last_event, default_event);
    EXPECT_TRUE(charger->connector_enabled());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);

    reset_last_event();
    constexpr EnableDisableSource enable_default{Enable_source::Unspecified, Enable_state::Enable, 10000};
    charger->enable_disable_initial_state_publish();
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_default);
    EXPECT_EQ(last_event, SessionEventEnum::Enabled);
    EXPECT_TRUE(charger->connector_enabled());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);

    // already enabled so no event
    reset_last_event();
    constexpr EnableDisableSource enable_source{Enable_source::CSMS, Enable_state::Enable, 100};
    EXPECT_TRUE(charger->enable_disable(0, enable_source));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source);
    EXPECT_EQ(last_event, default_event);
}

TEST_F(ChargerTest, EnableDisableSourceInitPlusStateDisabled) {
    charger->current_state(Charger::EvseState::Disabled);

    // check the default values on startup
    // this is the starting point for all tests
    auto last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, default_source);
    EXPECT_EQ(last_event, default_event);
    EXPECT_TRUE(charger->connector_enabled());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);

    reset_last_event();
    constexpr EnableDisableSource disable_default{Enable_source::Unspecified, Enable_state::Disable, 10000};
    charger->enable_disable_initial_state_publish();
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_default);
    EXPECT_EQ(last_event, SessionEventEnum::Disabled);
    EXPECT_TRUE(charger->connector_enabled());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);

    // already disabled so no event
    reset_last_event();
    constexpr EnableDisableSource disable_source{Enable_source::CSMS, Enable_state::Disable, 100};
    EXPECT_FALSE(charger->enable_disable(0, disable_source));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source);
    EXPECT_EQ(last_event, default_event);
}

TEST_F(ChargerTest, EnableDisableSourceConnectorEnabled0) {
    // connector_enabled must only change when a non-zero connector ID is used
    ASSERT_TRUE(charger->connector_enabled());

    constexpr EnableDisableSource enable_source{Enable_source::CSMS, Enable_state::Enable, 100};
    constexpr EnableDisableSource disable_source{Enable_source::CSMS, Enable_state::Disable, 100};

    // test with connector ID 0: connector_enabled must not change
    EXPECT_FALSE(charger->enable_disable(0, disable_source));
    EXPECT_TRUE(charger->connector_enabled());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);
    EXPECT_TRUE(charger->enable_disable(0, enable_source));
    EXPECT_TRUE(charger->connector_enabled());
    // tricky case, connector_enabled is true but the change was to connector 0
    // this is what the original code does ...
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);

    // force connector_enabled false
    EXPECT_FALSE(charger->enable_disable(1, disable_source));
    EXPECT_FALSE(charger->connector_enabled());

    // test with connector ID 0: connector_enabled must not change
    EXPECT_FALSE(charger->enable_disable(0, disable_source));
    EXPECT_FALSE(charger->connector_enabled());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);
    EXPECT_TRUE(charger->enable_disable(0, enable_source));
    EXPECT_FALSE(charger->connector_enabled());
    // enable on connector 0 does not change state to Idle
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);
}

TEST_F(ChargerTest, EnableDisableSourceConnectorEnabled1) {
    // connector_enabled must only change when a non-zero connector ID is used
    ASSERT_TRUE(charger->connector_enabled());

    constexpr EnableDisableSource enable_source{Enable_source::CSMS, Enable_state::Enable, 100};
    constexpr EnableDisableSource disable_source{Enable_source::CSMS, Enable_state::Disable, 100};

    // test with connector ID 1: connector_enabled must change
    EXPECT_FALSE(charger->enable_disable(1, disable_source));
    EXPECT_FALSE(charger->connector_enabled());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);
    EXPECT_TRUE(charger->enable_disable(1, enable_source));
    EXPECT_TRUE(charger->connector_enabled());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);
    EXPECT_FALSE(charger->enable_disable(1, disable_source));
    EXPECT_FALSE(charger->connector_enabled());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);
}

constexpr EnableDisableSource enable_source_10{Enable_source::CSMS, Enable_state::Enable, 10};
constexpr EnableDisableSource enable_source_100{Enable_source::CSMS, Enable_state::Enable, 100};
constexpr EnableDisableSource enable_source_1000{Enable_source::CSMS, Enable_state::Enable, 1000};
constexpr EnableDisableSource disable_source_10{Enable_source::CSMS, Enable_state::Disable, 10};
constexpr EnableDisableSource disable_source_100{Enable_source::CSMS, Enable_state::Disable, 100};
constexpr EnableDisableSource disable_source_1000{Enable_source::CSMS, Enable_state::Disable, 1000};
constexpr EnableDisableSource unassigned_source_10{Enable_source::CSMS, Enable_state::Unassigned, 10};
constexpr EnableDisableSource unassigned_source_100{Enable_source::CSMS, Enable_state::Unassigned, 100};
constexpr EnableDisableSource unassigned_source_1000{Enable_source::CSMS, Enable_state::Unassigned, 1000};

TEST_F(ChargerTest, EnableDisableTableSingleSource) {
    // enable_disable settings are added to a table
    // parse_enable_disable_source_table() processes the table and updates
    // active_enable_disable_source which is available via get_last_enable_disable_source()
    // enable_disable() updates the table and calls parse_enable_disable_source_table()

    // EnableDisableTable
    // Evaluation will be done based on priorities. 0 is the highest priority, 10000 the lowest
    // If all sources are unassigned, the connector is enabled
    // If two sources have the same priority, "disabled" has priority over "enabled"

    const int connector_id = 1; // use a consistent value

    const auto& enable_disable_source_table = charger->get_enable_disable_source_table();

    EXPECT_TRUE(enable_disable_source_table.empty());
    EXPECT_EQ(enable_disable_source_table.size(), 0);
    auto last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, default_source);

    // check source change of state

    EXPECT_TRUE(charger->enable_disable(connector_id, enable_source_100));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_100);

    EXPECT_FALSE(charger->enable_disable(connector_id, disable_source_100));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source_100);

    EXPECT_TRUE(charger->enable_disable(connector_id, unassigned_source_100));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    // unexpected
    EXPECT_EQ(last_source, default_source);

    // check source change of priority

    EXPECT_TRUE(charger->enable_disable(connector_id, enable_source_1000));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_1000);

    EXPECT_TRUE(charger->enable_disable(connector_id, enable_source_100));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_100);

    EXPECT_TRUE(charger->enable_disable(connector_id, enable_source_10));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_10);

    EXPECT_FALSE(charger->enable_disable(connector_id, disable_source_1000));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source_1000);

    EXPECT_FALSE(charger->enable_disable(connector_id, disable_source_100));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source_100);

    EXPECT_FALSE(charger->enable_disable(connector_id, disable_source_10));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source_10);

    // last_source is always the default since Unassigned
    // entries are ignored

    EXPECT_TRUE(charger->enable_disable(connector_id, unassigned_source_1000));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, default_source);

    EXPECT_TRUE(charger->enable_disable(connector_id, unassigned_source_100));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, default_source);

    EXPECT_TRUE(charger->enable_disable(connector_id, unassigned_source_10));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, default_source);
}

TEST_F(ChargerTest, EnableDisableTableSourceMulti) {
    // enable_disable settings are added to a table
    // parse_enable_disable_source_table() processes the table and updates
    // active_enable_disable_source which is available via get_last_enable_disable_source()
    // enable_disable() updates the table and calls parse_enable_disable_source_table()

    // EnableDisableTable
    // Evaluation will be done based on priorities. 0 is the highest priority, 10000 the lowest
    // If all sources are unassigned, the connector is enabled
    // If two sources have the same priority, "disabled" has priority over "enabled"

    const int connector_id = 1; // use a consistent value

    const auto& enable_disable_source_table = charger->get_enable_disable_source_table();

    EXPECT_TRUE(enable_disable_source_table.empty());
    EXPECT_EQ(enable_disable_source_table.size(), 0);
    auto last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, default_source);

    // check multiple sources are added to the table

    EXPECT_TRUE(charger->enable_disable(connector_id, enable_source_10));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_10);

    EXPECT_TRUE(charger->enable_disable(connector_id, {Enable_source::FirmwareUpdate, Enable_state::Enable, 11}));
    EXPECT_EQ(enable_disable_source_table.size(), 2);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_10);

    EXPECT_TRUE(charger->enable_disable(connector_id, {Enable_source::LocalAPI, Enable_state::Enable, 11}));
    EXPECT_EQ(enable_disable_source_table.size(), 3);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_10);

    EXPECT_TRUE(charger->enable_disable(connector_id, {Enable_source::LocalKeyLock, Enable_state::Enable, 11}));
    EXPECT_EQ(enable_disable_source_table.size(), 4);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_10);

    EXPECT_TRUE(charger->enable_disable(connector_id, {Enable_source::MobileApp, Enable_state::Enable, 11}));
    EXPECT_EQ(enable_disable_source_table.size(), 5);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_10);

    EXPECT_TRUE(charger->enable_disable(connector_id, {Enable_source::RemoteKeyLock, Enable_state::Enable, 11}));
    EXPECT_EQ(enable_disable_source_table.size(), 6);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_10);

    const EnableDisableSource disable_source{Enable_source::ServiceTechnician, Enable_state::Disable, 11};
    EXPECT_TRUE(charger->enable_disable(connector_id, disable_source));
    EXPECT_EQ(enable_disable_source_table.size(), 7);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_10);

    EXPECT_TRUE(charger->enable_disable(connector_id, {Enable_source::Unspecified, Enable_state::Enable, 11}));
    EXPECT_EQ(enable_disable_source_table.size(), 8);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_10);

    // update CSMS - next highest expected - disable_source
    EXPECT_FALSE(charger->enable_disable(connector_id, enable_source_100));
    EXPECT_EQ(enable_disable_source_table.size(), 8);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source);
}

TEST_F(ChargerTest, EnableDisableTablePriority) {
    // enable_disable settings are added to a table
    // parse_enable_disable_source_table() processes the table and updates
    // active_enable_disable_source which is available via get_last_enable_disable_source()
    // enable_disable() updates the table and calls parse_enable_disable_source_table()

    // EnableDisableTable
    // Evaluation will be done based on priorities. 0 is the highest priority, 10000 the lowest
    // If all sources are unassigned, the connector is enabled
    // If two sources have the same priority, "disabled" has priority over "enabled"

    const int connector_id = 1; // use a consistent value

    const auto& enable_disable_source_table = charger->get_enable_disable_source_table();

    EXPECT_TRUE(enable_disable_source_table.empty());
    EXPECT_EQ(enable_disable_source_table.size(), 0);
    auto last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, default_source);

    // check priority is being respected (via different sources)
    // base priority is 10 - higher values must be ignored

    EXPECT_FALSE(charger->enable_disable(connector_id, disable_source_10));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source_10);

    // ignored because disable has higher priority over enabled
    const EnableDisableSource next_expected{Enable_source::FirmwareUpdate, Enable_state::Enable, 10};
    EXPECT_FALSE(charger->enable_disable(connector_id, next_expected));
    EXPECT_EQ(enable_disable_source_table.size(), 2);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source_10);

    // ignored because unassigned is ignored
    EXPECT_FALSE(charger->enable_disable(connector_id, {Enable_source::LocalAPI, Enable_state::Unassigned, 9}));
    EXPECT_EQ(enable_disable_source_table.size(), 3);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source_10);

    // ignored because priority is lower
    EXPECT_FALSE(charger->enable_disable(connector_id, {Enable_source::LocalAPI, Enable_state::Disable, 12}));
    EXPECT_EQ(enable_disable_source_table.size(), 3);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source_10);

    // ignored because priority is even lower
    EXPECT_FALSE(charger->enable_disable(connector_id, {Enable_source::LocalAPI, Enable_state::Enable, 200}));
    EXPECT_EQ(enable_disable_source_table.size(), 3);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source_10);

    // overrides CSMS so it is ignored - expected is
    EXPECT_TRUE(charger->enable_disable(connector_id, unassigned_source_10));
    EXPECT_EQ(enable_disable_source_table.size(), 3);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, next_expected);

    // disabled takes priority
    const EnableDisableSource last_expected{Enable_source::LocalAPI, Enable_state::Disable, 10};
    EXPECT_FALSE(charger->enable_disable(connector_id, last_expected));
    EXPECT_EQ(enable_disable_source_table.size(), 3);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, last_expected);

    // higher priority
    const EnableDisableSource higher_expected{Enable_source::FirmwareUpdate, Enable_state::Enable, 5};
    EXPECT_TRUE(charger->enable_disable(connector_id, higher_expected));
    EXPECT_EQ(enable_disable_source_table.size(), 3);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, higher_expected);
}

TEST_F(ChargerTest, EnableDisableSourceEnable0) {
    constexpr EnableDisableSource sourceA{Enable_source::CSMS, Enable_state::Unassigned, 100};
    constexpr EnableDisableSource sourceB{Enable_source::FirmwareUpdate, Enable_state::Enable, 90};

    // enable from default state

    EXPECT_TRUE(charger->enable_disable(0, sourceA));
    auto last_source = charger->get_last_enable_disable_source();
    // Unassigned updates do not change the result from get_last_enable_disable_source()
    EXPECT_EQ(last_source, default_source);
    // There should not be an update event - default state is enabled
    EXPECT_EQ(last_event, default_event);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);
    EXPECT_TRUE(charger->connector_enabled()); // default state

    reset_last_event();
    EXPECT_TRUE(charger->enable_disable(0, sourceB));
    last_source = charger->get_last_enable_disable_source();
    // Unassigned updates do not change the result from get_last_enable_disable_source()
    EXPECT_EQ(last_source, sourceB);
    // There should not be an update event - enabled -> enabled
    EXPECT_EQ(last_event, default_event);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);
    EXPECT_TRUE(charger->connector_enabled()); // default state
}

TEST_F(ChargerTest, EnableDisableSourceEnable1A) {
    constexpr EnableDisableSource sourceA{Enable_source::CSMS, Enable_state::Disable, 100};
    constexpr EnableDisableSource sourceB{Enable_source::FirmwareUpdate, Enable_state::Enable, 90};

    // force a complete disable state
    EXPECT_FALSE(charger->enable_disable(1, sourceA));
    auto last_source = charger->get_last_enable_disable_source();
    // Unassigned updates do not change the result from get_last_enable_disable_source()
    EXPECT_EQ(last_source, sourceA);
    EXPECT_EQ(last_event, SessionEventEnum::Disabled);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);
    EXPECT_FALSE(charger->connector_enabled());

    // enable on connector 1
    reset_last_event();
    EXPECT_TRUE(charger->enable_disable(1, sourceB));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, sourceB);
    EXPECT_EQ(last_event, SessionEventEnum::Enabled);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);
    EXPECT_TRUE(charger->connector_enabled());
}

TEST_F(ChargerTest, EnableDisableSourceEnable1B) {
    constexpr EnableDisableSource sourceA{Enable_source::CSMS, Enable_state::Disable, 100};
    constexpr EnableDisableSource sourceB{Enable_source::FirmwareUpdate, Enable_state::Enable, 90};

    // force a complete disable state
    EXPECT_FALSE(charger->enable_disable(1, sourceA));
    auto last_source = charger->get_last_enable_disable_source();
    // Unassigned updates do not change the result from get_last_enable_disable_source()
    EXPECT_EQ(last_source, sourceA);
    EXPECT_EQ(last_event, SessionEventEnum::Disabled);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);
    EXPECT_FALSE(charger->connector_enabled());

    // enable on connector 0
    reset_last_event();
    EXPECT_TRUE(charger->enable_disable(0, sourceB));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, sourceB);
    EXPECT_EQ(last_event, SessionEventEnum::Enabled);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);
    EXPECT_FALSE(charger->connector_enabled());

    // enable on connector 1
    reset_last_event();
    EXPECT_TRUE(charger->enable_disable(1, sourceB));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, sourceB);
    // enable -> enable so no event
    EXPECT_EQ(last_event, default_event);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);
    EXPECT_TRUE(charger->connector_enabled());
}

TEST_F(ChargerTest, EnableDisableSourceDisable0) {
    constexpr EnableDisableSource sourceA{Enable_source::CSMS, Enable_state::Unassigned, 100};
    constexpr EnableDisableSource sourceB{Enable_source::FirmwareUpdate, Enable_state::Disable, 100};

    // disable from default state

    EXPECT_TRUE(charger->enable_disable(0, sourceA));
    auto last_source = charger->get_last_enable_disable_source();
    // Unassigned updates do not change the result from get_last_enable_disable_source()
    EXPECT_EQ(last_source, default_source);
    // This is possibly an error
    EXPECT_EQ(last_event, default_event);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);

    reset_last_event();
    EXPECT_FALSE(charger->enable_disable(0, sourceB));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, sourceB);
    EXPECT_EQ(last_event, SessionEventEnum::Disabled);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);
}

TEST_F(ChargerTest, EnableDisableSourceDisable1) {
    constexpr EnableDisableSource sourceA{Enable_source::CSMS, Enable_state::Unassigned, 100};
    constexpr EnableDisableSource sourceB{Enable_source::FirmwareUpdate, Enable_state::Disable, 100};

    // disable from default state

    EXPECT_TRUE(charger->enable_disable(0, sourceA));
    auto last_source = charger->get_last_enable_disable_source();
    // Unassigned updates do not change the result from get_last_enable_disable_source()
    EXPECT_EQ(last_source, default_source);
    // This is possibly an error
    EXPECT_EQ(last_event, default_event);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);

    reset_last_event();
    EXPECT_FALSE(charger->enable_disable(0, sourceB));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, sourceB);
    EXPECT_EQ(last_event, SessionEventEnum::Disabled);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);

    reset_last_event();
    EXPECT_FALSE(charger->enable_disable(1, sourceB));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, sourceB);
    // disable -> disable so no event
    EXPECT_EQ(last_event, default_event);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);
}

TEST_F(ChargerTest, EnableDisableSourceDisableEnable) {
    constexpr EnableDisableSource sourceA{Enable_source::CSMS, Enable_state::Unassigned, 100};
    constexpr EnableDisableSource sourceB{Enable_source::FirmwareUpdate, Enable_state::Disable, 100};
    constexpr EnableDisableSource sourceC{Enable_source::LocalAPI, Enable_state::Enable, 90};

    // default state
    EXPECT_TRUE(charger->enable_disable(0, sourceA));
    auto last_source = charger->get_last_enable_disable_source();
    // Unassigned updates do not change the result from get_last_enable_disable_source()
    EXPECT_EQ(last_source, default_source);
    // This is possibly an error
    EXPECT_EQ(last_event, default_event);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);

    // disable 0
    reset_last_event();
    EXPECT_FALSE(charger->enable_disable(0, sourceB));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, sourceB);
    EXPECT_EQ(last_event, SessionEventEnum::Disabled);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);

    // disable 1
    reset_last_event();
    EXPECT_FALSE(charger->enable_disable(1, sourceB));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, sourceB);
    // no event: disable -> disable
    EXPECT_EQ(last_event, default_event);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);

    // enable 0
    reset_last_event();
    EXPECT_TRUE(charger->enable_disable(0, sourceC));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, sourceC);
    EXPECT_EQ(last_event, SessionEventEnum::Enabled);
    // remains disabled because the enable was on connector 0
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);

    // enable 1
    reset_last_event();
    EXPECT_TRUE(charger->enable_disable(1, sourceC));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, sourceC);
    // enable->enable hence no event
    EXPECT_EQ(last_event, default_event);
    // updated because not connector 0
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);
}

// tests for cancel_transaction() / authorize() interaction
TEST_F(ChargerTest, DelayedAuthorizeAfterCancelTransactionIsIgnored) {
    auto& ctx = charger->get_shared_context();

    // Simulate an active charging session
    ctx.flag_transaction_active = true;
    ctx.session_active = true;
    ctx.flag_authorized = true;

    // External cancellation (e.g. OCPP RemoteStop)
    types::evse_manager::StopTransactionRequest stop_request;
    stop_request.reason = types::evse_manager::StopTransactionReason::Remote;
    EXPECT_TRUE(charger->cancel_transaction(stop_request));

    EXPECT_FALSE(ctx.flag_authorized);
    EXPECT_TRUE(ctx.flag_externally_cancelled);

    // Delayed authorization response arrives after the cancellation
    types::authorization::ProvidedIdToken token;
    token.id_token.value = "DELAYED_TOKEN";
    token.id_token.type = types::authorization::IdTokenType::Central;
    token.authorization_type = types::authorization::AuthorizationType::OCPP;

    types::authorization::ValidationResult validation_result;
    validation_result.authorization_status = types::authorization::AuthorizationStatus::Accepted;

    EXPECT_FALSE(charger->authorize(true, token, validation_result));

    // The delayed response must not restore authorization
    EXPECT_FALSE(ctx.flag_authorized);
    EXPECT_TRUE(ctx.flag_externally_cancelled);
}

TEST_F(ChargerTest, AuthorizeWhileDisableRequestedIsIgnored) {
    auto& ctx = charger->get_shared_context();
    ctx.current_state = Charger::EvseState::WaitingForAuthentication;
    ctx.session_active = true;
    ctx.flag_ev_plugged_in = true;
    ctx.flag_disable_requested = true;

    types::authorization::ProvidedIdToken token;
    token.id_token.value = "TOKEN";
    token.id_token.type = types::authorization::IdTokenType::ISO14443;
    token.authorization_type = types::authorization::AuthorizationType::RFID;
    types::authorization::ValidationResult validation_result;
    validation_result.authorization_status = types::authorization::AuthorizationStatus::Accepted;

    EXPECT_FALSE(charger->authorize(true, token, validation_result));
    EXPECT_FALSE(ctx.flag_authorized);
}

TEST_F(ChargerTest, AuthorizeAppliesToken) {
    auto& ctx = charger->get_shared_context();
    ctx.current_state = Charger::EvseState::WaitingForAuthentication;
    ctx.session_active = true;
    ctx.flag_ev_plugged_in = true;

    types::authorization::ProvidedIdToken token;
    token.id_token.value = "TOKEN";
    token.id_token.type = types::authorization::IdTokenType::ISO14443;
    token.authorization_type = types::authorization::AuthorizationType::RFID;
    types::authorization::ValidationResult validation_result;
    validation_result.authorization_status = types::authorization::AuthorizationStatus::Accepted;

    reset_last_event();
    EXPECT_TRUE(charger->authorize(true, token, validation_result));
    EXPECT_TRUE(ctx.flag_authorized);
    EXPECT_EQ(last_event, SessionEventEnum::Authorized);
}

// Test that disabling while a transaction is active goes through the proper
// StoppingCharging->Finished->Disabled sequence instead of jumping directly.
TEST_F(ChargerTest, DisableDuringActiveTransaction) {
    constexpr EnableDisableSource disable_source{Enable_source::CSMS, Enable_state::Disable, 100};

    auto& ctx = charger->get_shared_context();

    // Simulate an active charging session with contactors closed
    ctx.current_state = Charger::EvseState::Charging;
    ctx.flag_transaction_active = true;
    ctx.session_active = true;
    ctx.flag_authorized = true;
    ctx.contactor_open = false;

    reset_last_event();
    EXPECT_FALSE(charger->enable_disable(1, disable_source));

    // enable_disable calls run_state_machine synchronously: Charging->StoppingCharging.
    // Must NOT immediately jump to Disabled — session needs proper teardown.
    EXPECT_EQ(ctx.current_state, Charger::EvseState::StoppingCharging);
    EXPECT_TRUE(charger->flag_disable_requested());
    EXPECT_EQ(ctx.last_stop_transaction_reason, StopTransactionReason::EVSEDisabled);

    // Simulate relay opening and transaction already stopped
    ctx.contactor_open = true;
    ctx.flag_transaction_active = false;

    // State machine: StoppingCharging->Finished->Disabled (all in one loop)
    reset_last_event();
    charger->run_state_machine();
    EXPECT_EQ(ctx.current_state, Charger::EvseState::Disabled);
    EXPECT_EQ(last_event, SessionEventEnum::Disabled);
}

// Test that disabling while in WaitingForAuthentication (no transaction yet)
// ends the session and transitions to Disabled without going through StoppingCharging.
TEST_F(ChargerTest, DisableDuringWaitingForAuthentication) {
    constexpr EnableDisableSource disable_source{Enable_source::CSMS, Enable_state::Disable, 100};

    auto& ctx = charger->get_shared_context();

    // Simulate EV plugged in, waiting for auth — no transaction started yet
    ctx.current_state = Charger::EvseState::WaitingForAuthentication;
    ctx.session_active = true;
    ctx.flag_ev_plugged_in = true;
    ctx.flag_transaction_active = false;
    ctx.flag_authorized = false;

    reset_last_event();
    EXPECT_FALSE(charger->enable_disable(1, disable_source));

    // run_state_machine is called synchronously inside enable_disable, so by
    // the time enable_disable returns the state machine has already driven
    // WaitingForAuthentication -> Finished -> Disabled.
    EXPECT_EQ(ctx.current_state, Charger::EvseState::Disabled);
    EXPECT_EQ(last_event, SessionEventEnum::Disabled);
}

// Test that disabling while in Idle (no session) immediately transitions to Disabled
TEST_F(ChargerTest, DisableDuringIdle) {
    constexpr EnableDisableSource disable_source{Enable_source::CSMS, Enable_state::Disable, 100};

    auto& ctx = charger->get_shared_context();

    // Simulate EV plugged in, no session active
    ctx.current_state = Charger::EvseState::Idle;
    ctx.session_active = false;
    ctx.flag_ev_plugged_in = true;
    ctx.flag_transaction_active = false;
    ctx.flag_authorized = false;

    reset_last_event();
    EXPECT_FALSE(charger->enable_disable(1, disable_source));

    // Must immediately transition to Disabled
    EXPECT_EQ(ctx.current_state, Charger::EvseState::Disabled);
    EXPECT_EQ(last_event, SessionEventEnum::Disabled);
}

// ----------------------------------------------------------------------------
// tests for dlink_error()
// A D-LINK_ERROR normally restarts SLAC matching according to the ISO 15118-3
// error recovery sequence ([V2G3-M07-05]): CP X1 at once; during the session
// setup the state machine then holds X1 until the node left the logical network
// and applies E/F for T_step_EF (T_step_X1 -> T_step_EF); in the charging loop
// or while stopping it starts the configured reinitialization instead.
// When the session is being stopped for good or is already finished, the
// D-LINK_ERROR is just the consequence of the HLC session shutting down and
// matching must NOT be restarted, so the session can end in
// StoppingCharging -> Finished.

struct ChargerDlinkErrorTest : public ChargerTest {
    // never dereferenced: the IECStateMachine used here is the no-op stub below
    std::unique_ptr<evse_board_supportIntf> bsp_if;

    void SetUp() override {
        charger_bsp = std::make_unique<IECStateMachine>(bsp_if, true, false, false, 0);
        ChargerTest::SetUp();
    }

    void setup_hlc_session_in(Charger::EvseState state) {
        auto& ctx = charger->get_shared_context();
        ctx.current_state = state;
        ctx.pwm_running = true;
        ctx.hlc_charging_active = true;
        ctx.flag_transaction_active = true;
        ctx.flag_authorized = true;
        charger->get_hlc_use_5percent_current_session() = true;
    }
};

TEST_F(ChargerDlinkErrorTest, NoMatchingRestartWhenStoppingDeauthorized) {
    // Transaction stopped on request during cable check: auth is withdrawn and the
    // charger is in StoppingCharging when the dying HLC session reports D-LINK_ERROR
    setup_hlc_session_in(Charger::EvseState::StoppingCharging);
    auto& ctx = charger->get_shared_context();
    ctx.flag_authorized = false;

    charger->dlink_error();

    // Matching must not be restarted; PWM is switched off so the state machine can
    // proceed to Finished
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_FALSE(ctx.pwm_running);
}

TEST_F(ChargerDlinkErrorTest, NoMatchingRestartWhenStoppingWithoutTransaction) {
    setup_hlc_session_in(Charger::EvseState::StoppingCharging);
    auto& ctx = charger->get_shared_context();
    ctx.flag_transaction_active = false;

    charger->dlink_error();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_FALSE(ctx.pwm_running);
}

TEST_F(ChargerDlinkErrorTest, NoMatchingRestartWhenStoppingForDisable) {
    setup_hlc_session_in(Charger::EvseState::StoppingCharging);
    auto& ctx = charger->get_shared_context();
    ctx.flag_disable_requested = true;

    charger->dlink_error();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_FALSE(ctx.pwm_running);
}

TEST_F(ChargerDlinkErrorTest, NoMatchingRestartWhenFinished) {
    // The EV may drop to state B quickly after a requested stop, in which case the
    // charger reaches Finished (with PWM still running) before the dying HLC session
    // reports D-LINK_ERROR. This must not resurrect the finished session.
    setup_hlc_session_in(Charger::EvseState::Finished);
    auto& ctx = charger->get_shared_context();
    ctx.flag_transaction_active = false;
    ctx.flag_authorized = false;

    charger->dlink_error();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Finished);
    EXPECT_FALSE(ctx.pwm_running);
}

TEST_F(ChargerDlinkErrorTest, MatchingRestartDuringActiveSession) {
    // A D-LINK_ERROR during the session setup (e.g. a FAILED response of the HLC
    // stack with the transaction still running) switches CP to X1 at once and runs
    // the ISO 15118-3 error sequence: X1 until the node left the logical network,
    // then E/F for T_step_EF ([V2G3-M07-05]..[V2G3-M07-08]), back to
    // WaitingForAuthentication -- not the configured reinitialization, whose
    // duration is not bound to T_step_EF.
    setup_hlc_session_in(Charger::EvseState::PrepareCharging);
    charger->get_shared_context().flag_ev_plugged_in = true;
    int slac_resets{0};
    charger->signal_slac_reset.connect([&slac_resets] { ++slac_resets; });

    charger->dlink_error();

    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"X1"});
    EXPECT_FALSE(charger->get_shared_context().pwm_running);
    EXPECT_FALSE(charger->get_shared_context().reinit_requested);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);
    const auto& internal = charger->get_internal_context();
    EXPECT_TRUE(internal.t_step_X1_until_unmatched);
    EXPECT_EQ(internal.t_step_EF_return_state, Charger::EvseState::WaitingForAuthentication);
    EXPECT_EQ(internal.t_step_EF_return_pwm, 0.);

    charger->run_state_machine();

    // X1 is held for the node to leave the network (TP_match_leave) before E/F.
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);
    EXPECT_EQ(slac_resets, 1);
}

TEST_F(ChargerDlinkErrorTest, MatchingRestartWhileWaitingForAuthentication) {
    // Same sequence when the HLC session fails before the charger left WaitingForAuthentication.
    setup_hlc_session_in(Charger::EvseState::WaitingForAuthentication);

    charger->dlink_error();

    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"X1"});
    EXPECT_FALSE(charger->get_shared_context().reinit_requested);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);
    EXPECT_TRUE(charger->get_internal_context().t_step_X1_until_unmatched);
    EXPECT_EQ(charger->get_internal_context().t_step_EF_return_state, Charger::EvseState::WaitingForAuthentication);
}

TEST_F(ChargerDlinkErrorTest, MatchingRestartWhenStoppingToPause) {
    // StoppingCharging is also a transit state for EVSE-initiated pause: the session
    // continues afterwards, so the error recovery must still restart matching
    setup_hlc_session_in(Charger::EvseState::StoppingCharging);
    auto& ctx = charger->get_shared_context();
    ctx.flag_paused_by_evse = true;

    charger->dlink_error();

    // A pause continues the session: X1 at once, then the reinit sequence (the
    // energy transfer is stopped first; the T_step_X1/T_step_EF sequence is for
    // the session setup states).
    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"X1"});
    EXPECT_FALSE(ctx.pwm_running);
    EXPECT_TRUE(ctx.reinit_requested);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);

    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
}

// ----------------------------------------------------------------------------
// An EVSE-initiated HLC pause that is lifted resumes in PrepareCharging and restarts SLAC. Not when the
// pause is lifted by the unplug itself: the CP event's facts (flag_ev_plugged_in) are applied before the
// state machine runs, so the pass sees the EV gone and stops instead. Bench-found on MCS, where the
// resume restarted the data link on an empty wire and spent its whole restart budget there.

struct ChargerEvsePauseTest : public ChargerDlinkErrorTest {
    int slac_starts{0};

    /// Settled in ChargingPausedEVSE on an EVSE-initiated pause that is still held by NoEnergy.
    void setup_held_evse_pause() {
        setup_hlc_session_in(Charger::EvseState::ChargingPausedEVSE);
        auto& ctx = charger->get_shared_context();
        ctx.flag_ev_plugged_in = true;
        ctx.hlc_session_paused_by_evse = true;
        ctx.hlc_charging_terminate_pause = Charger::HlcTerminatePause::Terminate;
        charger->signal_slac_start.connect([this] { ++slac_starts; });
        charger->run_state_machine();
        ASSERT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);
        slac_starts = 0;
    }

    /// Energy is back: the next pass resumes, unless the EV is gone.
    void lift_pause() {
        // The socket caps at the cable rating, which is unset in this fixture.
        charger->get_shared_context().max_current_cable = 32.0f;
        charger->set_max_current(16.0f, std::chrono::steady_clock::now() + std::chrono::hours(1));
    }
};

TEST_F(ChargerEvsePauseTest, LiftedPauseResumesAndRestartsSlacWhilePluggedIn) {
    setup_held_evse_pause();
    lift_pause();

    // PowerOff only records the open contactor; the pass itself does the resuming.
    charger->process_event(CPEvent::PowerOff);

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_GE(slac_starts, 1);
}

TEST_F(ChargerEvsePauseTest, UnplugWhilePausedStopsInsteadOfResuming) {
    setup_held_evse_pause();
    lift_pause();

    charger->process_event(CPEvent::CarUnplugged);

    EXPECT_FALSE(charger->get_shared_context().flag_ev_plugged_in);
    EXPECT_NE(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_EQ(slac_starts, 0) << "no SLAC restart for a car that left";
}

// [V2G3-M07-27]: after a wake-up from an EV pause the PLC link has to be detected within T_conn_max_comm,
// else the EVSE applies E/F for T_step_EF and lets a new matching process start. The link lost during the
// sleep (reported by the matched-state link polling, dlink_established cleared) is the bench case:
// ISO 15118-5 PLCLinkStatus_003 / AC_004 re-key the tester's node while the SUT sleeps.
struct ChargerWakeupLinkTest : public ChargerDlinkErrorTest {
    /// Settled in ChargingPausedEV after an EV pause (PWM off), the link state as given.
    void setup_ev_pause(bool link_established) {
        setup_hlc_session_in(Charger::EvseState::ChargingPausedEV);
        auto& ctx = charger->get_shared_context();
        ctx.flag_ev_plugged_in = true;
        ctx.pwm_running = false;
        ctx.hlc_charging_terminate_pause = Charger::HlcTerminatePause::Pause;
        ctx.dlink_established = link_established;
    }

    /// The EV wakes the EVSE (the reconnect path arms the same watchdog as the BCB toggle).
    void wake_up() {
        charger->get_internal_context().hlc_session_restarted_by_ev = true;
        charger->run_state_machine();
        ASSERT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    }

    void expire_watchdog() {
        charger->get_internal_context().wakeup_link_deadline =
            std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
        charger->run_state_machine();
    }
};

TEST_F(ChargerWakeupLinkTest, NoLinkAfterWakeupRunsErrorSequenceWhenTConnMaxCommExpires) {
    setup_ev_pause(/*link_established=*/false);
    wake_up();
    ASSERT_TRUE(charger->get_internal_context().wakeup_link_deadline.has_value());

    // Still inside T_conn_max_comm: waiting for the link in PrepareCharging.
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);

    expire_watchdog();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
    EXPECT_FALSE(charger->get_internal_context().wakeup_link_deadline.has_value());
    EXPECT_EQ(charger->get_internal_context().t_step_EF_return_state, Charger::EvseState::PrepareCharging);
    EXPECT_GT(charger->get_internal_context().t_step_EF_return_pwm, 0.f) << "5 percent again after the E/F step";
}

// [V2G3-M07-27] holds for every duty cycle: an X1 / nominal PWM session (no 5 percent, e.g. a dc100 AC charger)
// gets the E/F step as well, although [V2G3-A09-13] rules out a SLAC retry after a failed matching there.
TEST_F(ChargerWakeupLinkTest, NoLinkAfterWakeupAtNominalPwmStillRunsTheEfStep) {
    setup_ev_pause(/*link_established=*/false);
    charger->get_hlc_use_5percent_current_session() = false;
    int slac_resets{0};
    charger->signal_slac_reset.connect([&slac_resets] { ++slac_resets; });
    wake_up();

    expire_watchdog();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
    EXPECT_EQ(charger->get_internal_context().t_step_EF_return_state, Charger::EvseState::PrepareCharging);
    EXPECT_EQ(charger->get_internal_context().t_step_EF_return_pwm, 0.f) << "nominal PWM after the E/F step";
    EXPECT_EQ(slac_resets, 1) << "the E/F step lets a new matching process start";
}

TEST_F(ChargerWakeupLinkTest, LeavingPrepareChargingDisarmsTheWatchdog) {
    setup_ev_pause(/*link_established=*/false);
    charger->get_hlc_use_5percent_current_session() = false;
    wake_up();
    ASSERT_TRUE(charger->get_internal_context().wakeup_link_deadline.has_value());

    // The EV charges basic at nominal PWM without a PLC link, past T_conn_max_comm.
    charger->get_shared_context().current_state = Charger::EvseState::Charging;
    charger->get_internal_context().wakeup_link_deadline =
        std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
    charger->run_state_machine();
    EXPECT_FALSE(charger->get_internal_context().wakeup_link_deadline.has_value());

    // A later PrepareCharging, e.g. after an EVSE pause, follows no wake-up: no E/F step.
    charger->get_shared_context().current_state = Charger::EvseState::PrepareCharging;
    charger->run_state_machine();
    EXPECT_NE(charger->current_state(), Charger::EvseState::T_step_EF);
}

// An EV that toggles B->C->B once more while it waits for the link passes through ChargingPausedEVSE.
TEST_F(ChargerWakeupLinkTest, SecondToggleWithoutLinkKeepsTheWatchdog) {
    setup_ev_pause(/*link_established=*/false);
    // The socket caps at the cable rating, which is unset in this fixture.
    charger->get_shared_context().max_current_cable = 32.0f;
    charger->set_max_current(16.0f, std::chrono::steady_clock::now() + std::chrono::hours(1));
    wake_up();

    charger->process_event(CPEvent::CarRequestedPower);
    charger->process_event(CPEvent::CarRequestedStopPower);
    for (int i = 0; i < 5 and charger->current_state() != Charger::EvseState::PrepareCharging; ++i) {
        charger->run_state_machine();
    }
    ASSERT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_TRUE(charger->get_internal_context().wakeup_link_deadline.has_value());

    expire_watchdog();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
}

TEST_F(ChargerWakeupLinkTest, LinkAfterWakeupDisarmsTheWatchdog) {
    setup_ev_pause(/*link_established=*/true);
    wake_up();

    // The link is there: PrepareCharging disarms the watchdog on its first pass and stays.
    EXPECT_FALSE(charger->get_internal_context().wakeup_link_deadline.has_value());
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
}

// [V2G3-M06-07]: with ac_limit_slac_init_retries (default), the 5% matching sequence (E/F, back to 5%) is
// retried C_sequ_retry = 2 times; the next timeout ends in X1 and later error routines are ignored.
TEST_F(ChargerDlinkErrorTest, SlacInitRetriesLimitedThenX1) {
    auto& ctx = charger->get_shared_context();
    charger->get_hlc_use_5percent_current_session() = true;
    int slac_resets{0};
    charger->signal_slac_reset.connect([&slac_resets] { ++slac_resets; });

    for (int retry = 0; retry < 2; retry++) {
        ctx.current_state = Charger::EvseState::WaitingForAuthentication;
        charger->request_error_sequence();
        EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
        EXPECT_TRUE(charger->get_hlc_use_5percent_current_session()) << "retry " << retry << " returns to 5%";
        EXPECT_EQ(slac_resets, retry + 1) << "every E/F resets SLAC";
    }

    ctx.current_state = Charger::EvseState::WaitingForAuthentication;
    charger->request_error_sequence();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
    EXPECT_FALSE(charger->get_hlc_use_5percent_current_session()) << "last timeout returns to X1";
    EXPECT_EQ(slac_resets, 3);

    ctx.current_state = Charger::EvseState::WaitingForAuthentication;
    charger->request_error_sequence();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_EQ(slac_resets, 3) << "no SLAC reset once the retries are exhausted";
}

TEST_F(ChargerDlinkErrorTest, NoFivePercentAfterLastSlacRetry) {
    // The final T_step_EF returns to WaitingForAuthentication, whose initialization must keep 5% off
    auto& ctx = charger->get_shared_context();
    auto& cfg = charger->get_config_context();
    cfg.ac_hlc_enabled = true;
    cfg.ac_hlc_use_5percent = true;
    cfg.sleep_before_enabling_pwm_hlc_mode_ms = 0;
    ctx.flag_ev_plugged_in = true;
    charger->get_hlc_use_5percent_current_session() = true;

    for (int timeout = 0; timeout < 3; timeout++) {
        ctx.current_state = Charger::EvseState::WaitingForAuthentication;
        charger->request_error_sequence();
    }
    ctx.current_state = Charger::EvseState::WaitingForAuthentication;
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_FALSE(charger->get_hlc_use_5percent_current_session());
}

TEST_F(ChargerDlinkErrorTest, FivePercentAfterEarlierSlacRetry) {
    auto& ctx = charger->get_shared_context();
    auto& cfg = charger->get_config_context();
    cfg.ac_hlc_enabled = true;
    cfg.ac_hlc_use_5percent = true;
    cfg.sleep_before_enabling_pwm_hlc_mode_ms = 0;
    ctx.flag_ev_plugged_in = true;
    charger->get_hlc_use_5percent_current_session() = true;

    ctx.current_state = Charger::EvseState::WaitingForAuthentication;
    charger->request_error_sequence();
    ctx.current_state = Charger::EvseState::WaitingForAuthentication;
    charger->run_state_machine();

    EXPECT_TRUE(charger->get_hlc_use_5percent_current_session());
}

TEST_F(ChargerDlinkErrorTest, NoSlacRetryWithNominalPwm) {
    // [V2G3-A09-13]: with nominal PWM the EVSE considers that no SLAC will be performed. SLAC is not reset
    // either: it is not relaunched before the next plug-in.
    auto& ctx = charger->get_shared_context();
    charger->get_hlc_use_5percent_current_session() = false;
    ctx.current_state = Charger::EvseState::PrepareCharging;
    ctx.pwm_running = true;
    int slac_resets{0};
    charger->signal_slac_reset.connect([&slac_resets] { ++slac_resets; });

    charger->request_error_sequence();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_TRUE(ctx.pwm_running) << "the PWM stays as it is";
    EXPECT_EQ(slac_resets, 0);
}

// A PnC authorization in a 5% session whose EV never starts the charging loop: the end of the data link switches
// to nominal PWM for basic charging with the authorization kept (ISO 15118-3 6.4.2.1, 7.5.2), instead of a return to
// WaitingForAuthentication.
struct ChargerPncWithoutChargingLoopTest : public ChargerDlinkErrorTest {
    void setup_pnc_authorized_waiting_for_charging_loop() {
        auto& ctx = charger->get_shared_context();
        auto& cfg = charger->get_config_context();
        cfg.charge_mode = Charger::ChargeMode::AC;
        cfg.ac_hlc_enabled = true;
        cfg.ac_hlc_use_5percent = true;
        setup_hlc_session_in(Charger::EvseState::WaitingForAuthentication);
        ctx.authorized_pnc = true;
        ctx.hlc_charging_active = false;
        ctx.flag_ev_plugged_in = true;
    }
};

TEST_F(ChargerPncWithoutChargingLoopTest, DlinkErrorFallsBackToNominalThroughX1AndEF) {
    setup_pnc_authorized_waiting_for_charging_loop();
    auto& ctx = charger->get_shared_context();
    auto& ictx = charger->get_internal_context();

    charger->dlink_error();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);
    EXPECT_TRUE(ictx.t_step_X1_until_unmatched) << "[V2G3-M07-05]: X1 first, E/F once unmatched";
    EXPECT_EQ(ictx.t_step_EF_return_state, Charger::EvseState::PrepareCharging);
    EXPECT_EQ(ictx.t_step_EF_return_pwm, 0.) << "nominal PWM is enabled by PrepareCharging";
    EXPECT_FALSE(charger->get_hlc_use_5percent_current_session());
    EXPECT_TRUE(ctx.flag_authorized) << "the PnC authorization is kept";
    EXPECT_TRUE(ctx.flag_transaction_active);
    EXPECT_FALSE(ctx.reinit_requested) << "SLAC is reset in X1 [V2G3-M07-06], not by the reinit sequence";
}

TEST_F(ChargerPncWithoutChargingLoopTest, TerminateFallsBackToNominalThroughEF) {
    setup_pnc_authorized_waiting_for_charging_loop();
    auto& ctx = charger->get_shared_context();
    auto& ictx = charger->get_internal_context();
    ctx.hlc_charging_terminate_pause = Charger::HlcTerminatePause::Terminate;

    EXPECT_FALSE(charger->dlink_terminate()) << "a clean terminate, not a link loss";

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
    EXPECT_EQ(ictx.t_step_EF_return_state, Charger::EvseState::PrepareCharging);
    EXPECT_EQ(ictx.t_step_EF_return_pwm, 0.) << "nominal PWM is enabled by PrepareCharging";
    EXPECT_FALSE(charger->get_hlc_use_5percent_current_session());
    EXPECT_TRUE(ctx.flag_authorized) << "the PnC authorization is kept";
    EXPECT_FALSE(ctx.reinit_requested);
}

// Outside the PnC fallback, a D-LINK_ERROR on 5 percent during session setup runs the generic -3 sequence and returns
// to WaitingForAuthentication: X2 -> X1 -> E/F -> X1/X2 [V2G3-M07-05], Unmatched within X1 [V2G3-M07-06], E/F once
// Unmatched [V2G3-M07-07] for at least T_step_EF [V2G3-M07-08], then X1/X2 ready for matching [V2G3-M07-09].
TEST_F(ChargerPncWithoutChargingLoopTest, DlinkErrorAfterChargingLoopRunsGenericX1AndEF) {
    setup_pnc_authorized_waiting_for_charging_loop();
    auto& ctx = charger->get_shared_context();
    auto& ictx = charger->get_internal_context();
    ctx.current_state = Charger::EvseState::PrepareCharging;
    ctx.hlc_charging_active = true;

    charger->dlink_error();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1) << "[V2G3-M07-05]";
    EXPECT_TRUE(ictx.t_step_X1_until_unmatched) << "[V2G3-M07-06], [V2G3-M07-07]";
    EXPECT_EQ(ictx.t_step_EF_return_state, Charger::EvseState::WaitingForAuthentication)
        << "the charging loop started: no PnC fallback to PrepareCharging";
    EXPECT_FALSE(ctx.reinit_requested) << "the reinit sequence skips Unmatched and T_step_EF";
}

TEST_F(ChargerPncWithoutChargingLoopTest, EimDlinkErrorRunsGenericX1AndEF) {
    setup_pnc_authorized_waiting_for_charging_loop();
    auto& ctx = charger->get_shared_context();
    auto& ictx = charger->get_internal_context();
    ctx.authorized_pnc = false;

    charger->dlink_error();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1) << "[V2G3-M07-05]";
    EXPECT_TRUE(ictx.t_step_X1_until_unmatched) << "[V2G3-M07-06], [V2G3-M07-07]";
    EXPECT_EQ(ictx.t_step_EF_return_state, Charger::EvseState::WaitingForAuthentication)
        << "EIM: no PnC fallback to PrepareCharging";
    EXPECT_FALSE(ctx.reinit_requested) << "the reinit sequence skips Unmatched and T_step_EF";
}

// A PnC authorization in WaitingForAuthentication before the EV started the charging loop
struct ChargerPncAuthorizationTest : public ChargerDlinkErrorTest {
    void setup_plugged_in(bool use_5percent) {
        auto& ctx = charger->get_shared_context();
        auto& cfg = charger->get_config_context();
        cfg.charge_mode = Charger::ChargeMode::AC;
        cfg.ac_hlc_enabled = true;
        cfg.ac_hlc_use_5percent = use_5percent;
        cfg.sleep_before_enabling_pwm_hlc_mode_ms = 0;
        ctx.flag_ev_plugged_in = true;
        ctx.max_current_cable = 32.0f;
        ctx.session_active = true;
        ctx.flag_authorized = false;
        ctx.flag_transaction_active = true;
        ctx.hlc_charging_active = false;
    }

    void authorize_pnc() {
        auto& ctx = charger->get_shared_context();
        ctx.current_state = Charger::EvseState::WaitingForAuthentication;
        charger->run_state_machine();
        ctx.flag_authorized = true;
        ctx.authorized_pnc = true;
        charger->run_state_machine();
    }
};

TEST_F(ChargerPncAuthorizationTest, FivePercentKeptUntilDataLinkEnds) {
    setup_plugged_in(true);

    authorize_pnc();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_TRUE(charger->get_hlc_use_5percent_current_session());
}

TEST_F(ChargerPncAuthorizationTest, X1WithoutDataLinkGoesToNominalPwm) {
    setup_plugged_in(false);

    authorize_pnc();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_FALSE(charger->get_hlc_use_5percent_current_session());
}

TEST_F(ChargerPncAuthorizationTest, X1StartKeptUntilDataLinkEnds) {
    // Figures 4 and 6 of ISO15118-3, branch a): X1 until V2G setup finished
    setup_plugged_in(false);
    charger->set_dlink_ready(true);

    authorize_pnc();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_FALSE(charger->get_hlc_use_5percent_current_session());
}

TEST_F(ChargerPncAuthorizationTest, X1StartDlinkErrorFallsBackToNominalThroughEF) {
    setup_plugged_in(false);
    charger->set_dlink_ready(true);
    authorize_pnc();
    auto& ictx = charger->get_internal_context();

    charger->dlink_error();

    // [V2G3-M07-04]: X1 -> E/F -> X1/X2
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);
    EXPECT_TRUE(ictx.t_step_X1_until_unmatched);
    EXPECT_EQ(ictx.t_step_EF_return_state, Charger::EvseState::PrepareCharging);
    EXPECT_EQ(ictx.t_step_EF_return_pwm, 0.);
    EXPECT_TRUE(charger->get_shared_context().flag_authorized);
    EXPECT_FALSE(charger->get_shared_context().reinit_requested);
}

TEST_F(ChargerPncAuthorizationTest, X1StartTerminateFallsBackToNominal) {
    setup_plugged_in(false);
    charger->set_dlink_ready(true);
    authorize_pnc();

    EXPECT_FALSE(charger->dlink_terminate());

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
    EXPECT_EQ(charger->get_internal_context().t_step_EF_return_state, Charger::EvseState::PrepareCharging);
    EXPECT_TRUE(charger->get_shared_context().flag_authorized);
}

TEST_F(ChargerPncAuthorizationTest, NominalPwmAfterLastSlacRetry) {
    // The last matching retry ends 5 percent for the session ([V2G3-M06-07]): no data link end follows
    setup_plugged_in(true);
    charger->get_hlc_use_5percent_current_session() = true;
    auto& ctx = charger->get_shared_context();
    for (int timeout = 0; timeout < 3; timeout++) {
        ctx.current_state = Charger::EvseState::WaitingForAuthentication;
        charger->request_error_sequence();
    }

    authorize_pnc();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_FALSE(charger->get_hlc_use_5percent_current_session());
}

// ac_enforce_hlc keeps 5% on after an EIM, unless the matching retries are exhausted before any HLC session was
// set up: then the session ends in nominal PWM like without the option
struct ChargerEnforceHlcTest : public ChargerDlinkErrorTest {
    void setup_eim_in_waiting_for_authentication() {
        auto& ctx = charger->get_shared_context();
        auto& cfg = charger->get_config_context();
        cfg.ac_hlc_enabled = true;
        cfg.ac_hlc_use_5percent = true;
        cfg.ac_enforce_hlc = true;
        cfg.sleep_before_enabling_pwm_hlc_mode_ms = 0;
        ctx.flag_ev_plugged_in = true;
        ctx.max_current_cable = 32.0f;
        // The initialization starts a session, which clears the authorization, unless one is active
        ctx.session_active = true;
        ctx.flag_authorized = true;
        ctx.authorized_pnc = false;
        ctx.flag_transaction_active = true;
        charger->get_hlc_use_5percent_current_session() = true;
    }

    void slac_init_timeouts(int count) {
        auto& ctx = charger->get_shared_context();
        for (int timeout = 0; timeout < count; timeout++) {
            ctx.current_state = Charger::EvseState::WaitingForAuthentication;
            charger->request_error_sequence();
        }
    }

    void authorize() {
        charger->get_shared_context().current_state = Charger::EvseState::WaitingForAuthentication;
        charger->run_state_machine();
    }
};

TEST_F(ChargerEnforceHlcTest, FivePercentKeptAfterEim) {
    setup_eim_in_waiting_for_authentication();
    slac_init_timeouts(1);

    authorize();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_TRUE(charger->get_hlc_use_5percent_current_session());
}

TEST_F(ChargerEnforceHlcTest, NominalPwmAfterLastSlacRetry) {
    setup_eim_in_waiting_for_authentication();
    slac_init_timeouts(3);

    authorize();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_FALSE(charger->get_hlc_use_5percent_current_session());
}

TEST_F(ChargerEnforceHlcTest, FivePercentKeptAfterEimWhenMatched) {
    // A match resets the count, so a later EIM in a session that matched keeps 5%
    setup_eim_in_waiting_for_authentication();
    slac_init_timeouts(2);
    charger->set_slac_matched(true);
    charger->set_slac_matched(false);
    slac_init_timeouts(1);

    authorize();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_TRUE(charger->get_hlc_use_5percent_current_session());
}

TEST_F(ChargerDlinkErrorTest, SlacRetryWithNominalPwmWhenNotLimited) {
    auto& ctx = charger->get_shared_context();
    charger->get_config_context().ac_limit_slac_init_retries = false;
    charger->get_hlc_use_5percent_current_session() = false;
    ctx.current_state = Charger::EvseState::PrepareCharging;

    charger->request_error_sequence();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
}

TEST_F(ChargerDlinkErrorTest, SlacInitRetriesUnlimitedWhenNotLimited) {
    auto& ctx = charger->get_shared_context();
    charger->get_config_context().ac_limit_slac_init_retries = false;
    charger->get_hlc_use_5percent_current_session() = true;

    for (int retry = 0; retry < 5; retry++) {
        ctx.current_state = Charger::EvseState::WaitingForAuthentication;
        charger->request_error_sequence();
        EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
        EXPECT_TRUE(charger->get_hlc_use_5percent_current_session());
    }
}

TEST_F(ChargerDlinkErrorTest, SlacMatchResetsRetryCount) {
    auto& ctx = charger->get_shared_context();
    charger->get_hlc_use_5percent_current_session() = true;

    for (int retry = 0; retry < 4; retry++) {
        ctx.current_state = Charger::EvseState::WaitingForAuthentication;
        charger->request_error_sequence();
        charger->set_slac_matched(true);
        charger->set_slac_matched(false);
        EXPECT_TRUE(charger->get_hlc_use_5percent_current_session());
    }
}

TEST_F(ChargerDlinkErrorTest, NoMatchingRestartWithNominalPwm) {
    // [V2G3-M07-12]: in nominal PWM mode (AC with HLC on nominal duty cycle), basic
    // charging continues and matching is not restarted on a D-LINK_ERROR
    setup_hlc_session_in(Charger::EvseState::Charging);
    charger->get_hlc_use_5percent_current_session() = false;

    charger->dlink_error();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Charging);
}

// request_error_sequence() is the SLAC module's error routine. Without an established data link, e.g. after
// TT_EVSE_SLAC_init expired, the EVSE goes to E/F directly ([V2G3-M06-07]). After a lost data link it goes through X1
// first and leaves the network there ([V2G3-M07-05..07]).
TEST_F(ChargerDlinkErrorTest, ErrorRoutineWithoutDataLinkGoesToStepEF) {
    auto& ctx = charger->get_shared_context();
    ctx.current_state = Charger::EvseState::WaitingForAuthentication;
    charger->get_hlc_use_5percent_current_session() = true;

    charger->request_error_sequence();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
}

// [V2G3-M07-08]: state F lasts at least T_step_EF (4 s) on the CP line. The BSP shows F later than it returns to
// X1, so T_step_EF holds F for T_step_EF plus a margin (200 ms) before the X1 pause.
TEST_F(ChargerDlinkErrorTest, StepEfHoldsStateFBeyondTStepEf) {
    constexpr int t_step_ef_ms = 4000;
    constexpr int margin_ms = 200;
    auto& ctx = charger->get_shared_context();
    ctx.flag_ev_plugged_in = true;
    charger->get_internal_context().t_step_EF_return_state = Charger::EvseState::WaitingForAuthentication;
    charger->current_state(Charger::EvseState::T_step_EF);
    charger->run_state_machine();
    ASSERT_EQ(observed_cp_state_commands, std::vector<std::string>{"F"});

    const auto in_state_for = [this](int ms) {
        charger->get_internal_context().current_state_started =
            std::chrono::system_clock::now() - std::chrono::milliseconds(ms);
        charger->run_state_machine();
    };
    in_state_for(t_step_ef_ms + margin_ms / 2);
    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"F"}) << "F still held after exactly T_step_EF";

    in_state_for(t_step_ef_ms + margin_ms);
    EXPECT_EQ(observed_cp_state_commands, (std::vector<std::string>{"F", "X1"})) << "X1 pause after the margin";
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
}

TEST_F(ChargerDlinkErrorTest, ErrorRoutineAfterLostDataLinkGoesThroughX1) {
    auto& ctx = charger->get_shared_context();
    ctx.current_state = Charger::EvseState::WaitingForAuthentication;
    charger->get_hlc_use_5percent_current_session() = true;
    charger->set_dlink_ready(true);
    charger->set_dlink_ready(false);

    charger->request_error_sequence();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);
    EXPECT_FALSE(ctx.dlink_established);
}

TEST_F(ChargerDlinkErrorTest, ErrorRoutineAfterHlcDlinkErrorGoesToStepEF) {
    // The HLC D-LINK_ERROR runs the X1 / E/F sequence itself: an error routine arriving during it changes
    // nothing, one after it is a new matching failure without a data link and goes to E/F directly.
    setup_hlc_session_in(Charger::EvseState::WaitingForAuthentication);
    charger->set_dlink_ready(true);

    charger->dlink_error();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);
    charger->request_error_sequence();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);

    charger->current_state(Charger::EvseState::WaitingForAuthentication); // the sequence ended
    charger->request_error_sequence();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
}

// A link lost during an EV pause: the error routine meets a state it does not act in and no HLC session is left to
// report the loss. The matching failure on the resume is a new one and goes to E/F directly.
TEST_F(ChargerDlinkErrorTest, ErrorRoutineIgnoredDuringPauseStillClearsDataLink) {
    auto& ctx = charger->get_shared_context();
    ctx.current_state = Charger::EvseState::ChargingPausedEV;
    charger->get_hlc_use_5percent_current_session() = true;
    charger->set_dlink_ready(true);

    charger->request_error_sequence();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEV);

    ctx.current_state = Charger::EvseState::PrepareCharging;
    charger->request_error_sequence();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
}

// A link lost while basic charging at nominal PWM is paused runs the same sequence as in PrepareCharging
// ([V2G3-M07-05]) and returns to the pause.
TEST_F(ChargerDlinkErrorTest, ErrorRoutineDuringBasicPauseAtNominalPwmGoesThroughX1) {
    for (const auto paused : {Charger::EvseState::ChargingPausedEV, Charger::EvseState::ChargingPausedEVSE}) {
        auto& ctx = charger->get_shared_context();
        charger->get_config_context().charge_mode = Charger::ChargeMode::AC;
        ctx.current_state = paused;
        ctx.hlc_charging_active = false;
        charger->get_hlc_use_5percent_current_session() = false;
        charger->set_dlink_ready(true);

        charger->request_error_sequence();

        EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);
        EXPECT_TRUE(charger->get_internal_context().t_step_X1_until_unmatched);
        EXPECT_EQ(charger->get_internal_context().t_step_EF_return_state, paused);
        EXPECT_FALSE(ctx.dlink_established);
    }
}

// CM_VALIDATE at a nominal duty cycle: the EV toggles B-C-B while the matching runs. These edges are no charge
// requests; taken as such they closed the contactor and left the charger paused, where a lost link went unnoticed
// (ISO 15118-5 TC_SECC_AC_VTB_PLCLinkStatus_006).
struct ChargerValidationToggleTest : public ChargerDlinkErrorTest {
    void setup_authorized_at_nominal_pwm() {
        auto& ctx = charger->get_shared_context();
        auto& cfg = charger->get_config_context();
        cfg.charge_mode = Charger::ChargeMode::AC;
        cfg.ac_hlc_enabled = true;
        ctx.current_state = Charger::EvseState::PrepareCharging;
        ctx.flag_ev_plugged_in = true;
        ctx.flag_transaction_active = true;
        ctx.flag_authorized = true;
        ctx.hlc_charging_active = false;
        ctx.max_current_cable = 32.0f;
        charger->get_hlc_use_5percent_current_session() = false;
        charger->set_max_current(16.0f, std::chrono::steady_clock::now() + std::chrono::hours(1));
        charger->run_state_machine();
        ASSERT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    }

    void bcb_toggle() {
        charger->process_event(CPEvent::CarRequestedPower);
        EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
        charger->process_event(CPEvent::CarRequestedStopPower);
        EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    }
};

TEST_F(ChargerValidationToggleTest, TogglesDuringMatchingStayInPrepareCharging) {
    setup_authorized_at_nominal_pwm();
    charger->set_matching_started(true);

    bcb_toggle();
    bcb_toggle();

    charger->set_slac_matched(true);
    charger->set_dlink_ready(true);
    charger->request_error_sequence();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1) << "[V2G3-M07-05]";
}

// IEC 61851-1 Table A.6 sequence 4: a state C that outlasts a toggle is a charge request, also during the matching.
TEST_F(ChargerValidationToggleTest, StateCLongerThanAToggleStartsChargingDuringMatching) {
    setup_authorized_at_nominal_pwm();
    charger->set_matching_started(true);
    charger->process_event(CPEvent::CarRequestedPower);
    ASSERT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);

    charger->get_internal_context().car_requested_power_at -= std::chrono::seconds(1);
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Charging);
}

TEST_F(ChargerValidationToggleTest, StateCStartsChargingOnceMatched) {
    setup_authorized_at_nominal_pwm();
    charger->set_matching_started(true);
    charger->process_event(CPEvent::CarRequestedPower);
    ASSERT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);

    charger->set_slac_matched(true);
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Charging);
}

TEST_F(ChargerValidationToggleTest, StateCWithoutMatchingStartsChargingAtOnce) {
    setup_authorized_at_nominal_pwm();

    charger->process_event(CPEvent::CarRequestedPower);

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Charging);
}

// The HLC reports the lost link while the EVSE is still in the X1 of the error sequence; the reinit it requests
// replaces T_step_X1 without running its exit. The next ordinary T_step_X1 must not inherit the link-loss handling.
TEST_F(ChargerDlinkErrorTest, LinkLossX1DoesNotOutliveReinit) {
    setup_hlc_session_in(Charger::EvseState::WaitingForAuthentication);
    charger->set_dlink_ready(true);
    charger->request_error_sequence();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);

    charger->dlink_error();
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::Reinit);

    int slac_resets = 0;
    charger->signal_slac_reset.connect([&slac_resets] { ++slac_resets; });
    charger->current_state(Charger::EvseState::T_step_X1);
    charger->run_state_machine();

    EXPECT_EQ(slac_resets, 0);
}

// ----------------------------------------------------------------------------
// X1 timer after a positive SessionStopRes: [V2G-DC-968] retain time, except after a terminate on an MCS
// connector, where IEC 61851-23-3 Table CC.111 t109 lets the EVSE open S S3 only 5 s after the Res.

struct ChargerSessionStopX1Test : public ChargerDlinkErrorTest {
    std::chrono::milliseconds armed_hold() {
        const auto& deadline = charger->get_internal_context().session_stop_pwm_off_deadline;
        EXPECT_TRUE(deadline.has_value());
        if (not deadline.has_value()) {
            return std::chrono::milliseconds{0};
        }
        return std::chrono::ceil<std::chrono::milliseconds>(deadline.value() - std::chrono::steady_clock::now());
    }

    void expire_x1_timer() {
        charger->get_internal_context().session_stop_pwm_off_deadline =
            std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
    }
};

TEST_F(ChargerSessionStopX1Test, CcsTerminateUsesRetainTime) {
    setup_hlc_session_in(Charger::EvseState::Charging);
    charger->notify_session_stop_res_sent(types::iso15118::SessionStopAction::Terminate);

    EXPECT_GT(armed_hold(), std::chrono::milliseconds(1450));
    EXPECT_LE(armed_hold(), std::chrono::milliseconds(1550));
}

TEST_F(ChargerSessionStopX1Test, McsTerminateHoldsSS3ForFiveSeconds) {
    charger->set_mcs_connector(true);
    setup_hlc_session_in(Charger::EvseState::Charging);
    charger->notify_session_stop_res_sent(types::iso15118::SessionStopAction::Terminate);

    EXPECT_GT(armed_hold(), std::chrono::milliseconds(4900));
    EXPECT_LE(armed_hold(), std::chrono::milliseconds(5000));
}

TEST_F(ChargerSessionStopX1Test, McsPauseUsesRetainTime) {
    charger->set_mcs_connector(true);
    setup_hlc_session_in(Charger::EvseState::Charging);
    charger->notify_session_stop_res_sent(types::iso15118::SessionStopAction::Pause);

    EXPECT_GT(armed_hold(), std::chrono::milliseconds(1450));
    EXPECT_LE(armed_hold(), std::chrono::milliseconds(1550));
}

TEST_F(ChargerSessionStopX1Test, McsFailedTerminationSwitchesToX1AtOnce) {
    charger->set_mcs_connector(true);
    setup_hlc_session_in(Charger::EvseState::Charging);
    charger->notify_session_stop_res_sent(types::iso15118::SessionStopAction::FailedTermination);

    EXPECT_FALSE(charger->get_internal_context().session_stop_pwm_off_deadline.has_value());
    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"X1"});
}

TEST_F(ChargerSessionStopX1Test, McsTerminateKeepsSS3ClosedUntilTheHoldExpires) {
    charger->set_mcs_connector(true);
    setup_hlc_session_in(Charger::EvseState::Charging);
    charger->get_shared_context().flag_ev_plugged_in = true;

    charger->notify_session_stop_res_sent(types::iso15118::SessionStopAction::Terminate);
    // The data link goes down with the EV's TCP close and the EV leaves C, long before the hold has run out.
    EXPECT_FALSE(charger->dlink_terminate());
    charger->current_state(Charger::EvseState::ChargingPausedEV);
    charger->run_state_machine();
    charger->run_state_machine();
    EXPECT_TRUE(observed_cp_state_commands.empty());
    EXPECT_TRUE(charger->get_shared_context().pwm_running);

    expire_x1_timer();
    charger->run_state_machine();
    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"X1"});
    EXPECT_FALSE(charger->get_internal_context().session_stop_pwm_off_deadline.has_value());
}

} // namespace

// ----------------------------------------------------------------------------
// the following code is stubs to enable testing Charger in isolation.
// If these stubs are needed elsewhere then they could go into separate files

// ----------------------------------------------------------------------------
// backtrace stub
namespace Everest {
void signal_handler(int signo) {
}
void install_backtrace_handler() {
}
void request_backtrace(pthread_t id) {
}
} // namespace Everest

namespace module {

// ----------------------------------------------------------------------------
// Minimum time in X1 before PWM is enabled again (basic AC charging)
// IEC 61851-1:2017 Table A.6 sequence 9.2: the EVSE may stop the PWM at any
// time, but if it enables it again (sequence 3.1) it shall have waited at
// least 3 s in X1. Energy management toggling around the 6 A minimum must not
// make the PWM flicker faster than that.

struct ChargerMinX1Test : public ChargerTest {
    // never dereferenced: the IECStateMachine used here is the no-op stub below
    std::unique_ptr<evse_board_supportIntf> bsp_if;

    void SetUp() override {
        charger_bsp = std::make_unique<IECStateMachine>(bsp_if, true, false, false, 0);
        ChargerTest::SetUp();
        // basic AC session, EV plugged in and authorized, 32 A cable
        auto& ctx = charger->get_shared_context();
        ctx.flag_transaction_active = true;
        ctx.flag_authorized = true;
        ctx.flag_ev_plugged_in = true;
        ctx.max_current_cable = 32.;
        ctx.hlc_charging_active = false;
        set_power(16.);
    }

    void set_power(float ampere) {
        charger->set_max_current(ampere, std::chrono::steady_clock::now() + std::chrono::hours(1));
    }

    // pretend the PWM has been off for the given time
    void pwm_off_since(std::chrono::milliseconds ago) {
        charger->get_internal_context().pwm_switched_off_at = std::chrono::steady_clock::now() - ago;
    }

    bool pwm_on() {
        auto& ctx = charger->get_shared_context();
        return ctx.pwm_running and charger->get_internal_context().update_pwm_last_duty_cycle < 1.;
    }
};

TEST_F(ChargerMinX1Test, ResumeFromPausedEvseWaitsInX1) {
    // Charging with PWM on; the energy manager drops below 6 A: pause by EVSE
    auto& ctx = charger->get_shared_context();
    ctx.pwm_running = true;
    charger->get_internal_context().update_pwm_last_duty_cycle = 0.1;
    set_power(0.);
    charger->current_state(Charger::EvseState::ChargingPausedEVSE);
    charger->run_state_machine();
    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"X1"});
    EXPECT_FALSE(pwm_on());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);

    // Energy is back right away: still no PWM, we have to stay in X1 for 3 s
    set_power(16.);
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);
    EXPECT_FALSE(pwm_on());

    // Just before the 3 s are over: still waiting
    pwm_off_since(std::chrono::milliseconds(2900));
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);
    EXPECT_FALSE(pwm_on());

    // 3 s in X1: resume, PrepareCharging enables the PWM
    pwm_off_since(std::chrono::milliseconds(3000));
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_TRUE(pwm_on());
}

TEST_F(ChargerMinX1Test, ResumeFromPausedEvseIsImmediateWhenPwmWasOffLongEnough) {
    // PWM already off for a long time (e.g. pause started minutes ago)
    auto& ctx = charger->get_shared_context();
    ctx.pwm_running = false;
    pwm_off_since(std::chrono::minutes(5));
    charger->current_state(Charger::EvseState::ChargingPausedEVSE);
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_TRUE(pwm_on());
}

TEST_F(ChargerMinX1Test, RepeatedX1DoesNotRestartTheTimer) {
    // The pause switches to X1 once; a later X1 while PWM is already off (as StoppingCharging does on entry)
    // must not restart the 3 s
    auto& ctx = charger->get_shared_context();
    ctx.pwm_running = true;
    charger->get_internal_context().update_pwm_last_duty_cycle = 0.1;
    set_power(0.);
    charger->current_state(Charger::EvseState::ChargingPausedEVSE);
    charger->run_state_machine();
    ASSERT_TRUE(charger->get_internal_context().pwm_switched_off_at.has_value());
    EXPECT_FALSE(pwm_on());

    pwm_off_since(std::chrono::milliseconds(2000));
    const auto backdated = charger->get_internal_context().pwm_switched_off_at.value();
    charger->current_state(Charger::EvseState::StoppingCharging);
    charger->run_state_machine();
    EXPECT_GE(observed_cp_state_commands.size(), 2u);
    EXPECT_EQ(charger->get_internal_context().pwm_switched_off_at.value(), backdated);
}

TEST_F(ChargerMinX1Test, PrepareChargingPowerToggleWaitsInX1) {
    // EV in state B waiting in PrepareCharging, PWM on with 16 A
    auto& ctx = charger->get_shared_context();
    charger->current_state(Charger::EvseState::PrepareCharging);
    charger->run_state_machine();
    ASSERT_TRUE(pwm_on());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);

    // Energy drops below 6 A: duty cycle goes to 100 % (X1) immediately, that is allowed
    set_power(0.);
    charger->run_state_machine();
    EXPECT_FALSE(pwm_on());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);

    // Energy is back 1 s later: PWM must stay off
    pwm_off_since(std::chrono::milliseconds(1000));
    set_power(16.);
    charger->run_state_machine();
    EXPECT_FALSE(pwm_on());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);

    // After 3 s in X1 the PWM comes back
    pwm_off_since(std::chrono::milliseconds(3000));
    charger->run_state_machine();
    EXPECT_TRUE(pwm_on());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
}

TEST_F(ChargerMinX1Test, ReplugAfterUnplugEnablesPwmImmediately) {
    // Charging with PWM on; the EV is unplugged: Idle switches to X1
    auto& ctx = charger->get_shared_context();
    ctx.pwm_running = true;
    charger->get_internal_context().update_pwm_last_duty_cycle = 0.27;
    ctx.flag_ev_plugged_in = false;
    charger->get_internal_context().last_state_detect_state_change = Charger::EvseState::Finished;
    charger->current_state(Charger::EvseState::Idle);
    charger->run_state_machine();
    ASSERT_FALSE(pwm_on());
    EXPECT_FALSE(charger->get_internal_context().pwm_switched_off_at.has_value());

    // Replug within 3 s: the new session enables PWM at once, seq. 9.2 does not apply after state A
    ctx.flag_ev_plugged_in = true;
    ctx.max_current_cable = 32.;
    ctx.flag_authorized = true;
    ctx.flag_transaction_active = true;
    charger->current_state(Charger::EvseState::PrepareCharging);
    charger->run_state_machine();
    EXPECT_TRUE(pwm_on());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
}

// An EVSE pause requested before charging started (e.g. a transaction resumed after an OCPP 2.1 reset without
// TxCtrlr.AllowEnergyTransferResumption) must not close the contactor first
TEST_F(ChargerMinX1Test, EvsePauseBeforeChargingGoesToPausedWithoutCharging) {
    auto& ctx = charger->get_shared_context();
    ctx.flag_ev_plugged_in = true;
    ctx.max_current_cable = 32.;
    ctx.flag_authorized = true;
    ctx.flag_transaction_active = true;
    ctx.flag_paused_by_evse = true;
    ctx.iec_allow_close_contactor = true;
    int charging_started{0};
    charger->signal_simple_event.connect([&charging_started](types::evse_manager::SessionEventEnum event) {
        if (event == types::evse_manager::SessionEventEnum::ChargingStarted) {
            ++charging_started;
        }
    });

    charger->current_state(Charger::EvseState::PrepareCharging);
    charger->run_state_machine();
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);
    EXPECT_EQ(charging_started, 0);
    EXPECT_FALSE(pwm_on());
}

// Before an ISO 15118 data link exists, X1 tells the EV that the EVSE is not ready
TEST_F(ChargerMinX1Test, EvsePauseBeforeChargingWithoutDataLinkSwitchesToX1) {
    auto& ctx = charger->get_shared_context();
    ctx.flag_paused_by_evse = true;
    ctx.iec_allow_close_contactor = true;
    charger->get_hlc_use_5percent_current_session() = true;
    int hlc_stops{0};
    charger->signal_hlc_stop_charging.connect([&hlc_stops]() { ++hlc_stops; });

    charger->current_state(Charger::EvseState::PrepareCharging);
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);
    EXPECT_FALSE(pwm_on());
    EXPECT_EQ(hlc_stops, 0);
}

// An ISO 15118 session in progress is told to stop before the contactors close; PWM stays on for it to end in order
TEST_F(ChargerMinX1Test, EvsePauseBeforeChargingWithDataLinkTellsTheEv) {
    auto& ctx = charger->get_shared_context();
    ctx.flag_paused_by_evse = true;
    ctx.iec_allow_close_contactor = true;
    ctx.hlc_allow_close_contactor = true;
    ctx.dlink_established = true;
    // the data link was set up with 5 % PWM
    ctx.pwm_running = true;
    charger->get_internal_context().update_pwm_last_duty_cycle = 0.05;
    charger->get_hlc_use_5percent_current_session() = true;
    int hlc_stops{0};
    int charging_started{0};
    charger->signal_hlc_stop_charging.connect([&hlc_stops]() { ++hlc_stops; });
    charger->signal_simple_event.connect([&charging_started](types::evse_manager::SessionEventEnum event) {
        if (event == types::evse_manager::SessionEventEnum::ChargingStarted) {
            ++charging_started;
        }
    });

    charger->current_state(Charger::EvseState::PrepareCharging);
    charger->run_state_machine();
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);
    EXPECT_EQ(hlc_stops, 1);
    EXPECT_EQ(charging_started, 0);
    EXPECT_TRUE(pwm_on());
}

TEST_F(ChargerMinX1Test, EvsePauseBeforeChargingInDcTellsTheEvWithoutPowerOn) {
    charger->get_config_context().charge_mode = Charger::ChargeMode::DC;
    auto& ctx = charger->get_shared_context();
    ctx.flag_paused_by_evse = true;
    ctx.iec_allow_close_contactor = true;
    ctx.hlc_allow_close_contactor = true;
    ctx.dlink_established = true;
    int hlc_stops{0};
    charger->signal_hlc_stop_charging.connect([&hlc_stops]() { ++hlc_stops; });

    charger->current_state(Charger::EvseState::PrepareCharging);
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);
    EXPECT_EQ(hlc_stops, 1);
}

// The marker of an ISO 15118 session paused before charging belongs to that session only: a later basic charging
// session paused by the EVSE switches PWM off
TEST_F(ChargerMinX1Test, HlcPauseBeforeChargingDoesNotOutliveTheSession) {
    auto& ctx = charger->get_shared_context();
    ctx.flag_paused_by_evse = true;
    ctx.iec_allow_close_contactor = true;
    ctx.hlc_allow_close_contactor = true;
    ctx.dlink_established = true;
    ctx.pwm_running = true;
    charger->get_internal_context().update_pwm_last_duty_cycle = 0.05;
    charger->get_hlc_use_5percent_current_session() = true;
    charger->current_state(Charger::EvseState::PrepareCharging);
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);

    // the EV leaves
    ctx.flag_ev_plugged_in = false;
    charger->current_state(Charger::EvseState::Idle);
    charger->run_state_machine();

    // next session: basic charging, paused by the EVSE
    charger->get_hlc_use_5percent_current_session() = false;
    ctx.dlink_established = false;
    ctx.hlc_charging_active = false;
    ctx.flag_ev_plugged_in = true;
    ctx.flag_authorized = true;
    ctx.flag_transaction_active = true;
    ctx.flag_paused_by_evse = true;
    ctx.pwm_running = true;
    charger->get_internal_context().update_pwm_last_duty_cycle = 0.25;
    charger->current_state(Charger::EvseState::ChargingPausedEVSE);
    charger->run_state_machine();
    EXPECT_FALSE(pwm_on());
}

// Any EVSE pause before charging, also one requested through the API, ends an ISO 15118-2 session before a
// contactor closes
TEST_F(ChargerMinX1Test, ApiPauseBeforeChargingEndsTheIso15118Session) {
    charger->get_config_context().charge_mode = Charger::ChargeMode::DC;
    auto& ctx = charger->get_shared_context();
    ctx.iec_allow_close_contactor = true;
    ctx.hlc_allow_close_contactor = true;
    ctx.dlink_established = true;
    int hlc_stops{0};
    charger->signal_hlc_stop_charging.connect([&hlc_stops]() { ++hlc_stops; });

    ASSERT_TRUE(charger->pause_charging());
    charger->current_state(Charger::EvseState::PrepareCharging);
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);
    EXPECT_EQ(hlc_stops, 1);
}

TEST_F(ChargerMinX1Test, EvPauseKeepsNominalPwm) {
    // Charging with PWM on and the relays closed
    auto& ctx = charger->get_shared_context();
    ctx.pwm_running = true;
    charger->get_internal_context().update_pwm_last_duty_cycle = 0.27;
    ctx.contactor_open = false;
    ctx.iec_allow_close_contactor = true;
    charger->current_state(Charger::EvseState::Charging);
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::Charging);
    ASSERT_TRUE(pwm_on());

    // EV goes C->B (CPEvent::CarRequestedStopPower) because it is full: the PWM stays on, X1 followed by PWM would
    // wake it up again
    ctx.iec_allow_close_contactor = false;
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_TRUE(pwm_on());

    // Relays are open (CPEvent::PowerOff): the pause was initiated by the EV
    ctx.contactor_open = true;
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEV);
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEV);
    EXPECT_TRUE(pwm_on());
    EXPECT_TRUE(observed_cp_state_commands.empty());
}

TEST_F(ChargerMinX1Test, EvPauseSwitchesToX1WhenTheTransactionStopsBeforeTheRelaysOpen) {
    auto& ctx = charger->get_shared_context();
    ctx.pwm_running = true;
    charger->get_internal_context().update_pwm_last_duty_cycle = 0.27;
    ctx.contactor_open = false;
    ctx.iec_allow_close_contactor = false;
    charger->current_state(Charger::EvseState::StoppingCharging);
    charger->run_state_machine();
    ASSERT_TRUE(pwm_on());

    ctx.flag_transaction_active = false;
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"X1"});
    EXPECT_FALSE(pwm_on());

    ctx.contactor_open = true;
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Finished);
    EXPECT_FALSE(pwm_on());
}

TEST_F(ChargerMinX1Test, EvseStopInStoppingChargingSwitchesToX1) {
    auto& ctx = charger->get_shared_context();
    ctx.pwm_running = true;
    charger->get_internal_context().update_pwm_last_duty_cycle = 0.27;
    ctx.contactor_open = false;
    ctx.flag_paused_by_evse = true;
    charger->current_state(Charger::EvseState::StoppingCharging);
    charger->run_state_machine();
    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"X1"});
    EXPECT_FALSE(pwm_on());
}

// CP states E and F switch the PWM off as well. cp_state_E()/cp_state_F() are private, so they are reached through
// the Reinit state, whose configured method is in shared_context. Reinit ends with cp_state_X1(), which must not
// restart the timer: the time in E/F counts towards the 3 s.
TEST_F(ChargerMinX1Test, CpStateFArmsTheTimer) {
    auto& ctx = charger->get_shared_context();
    ctx.pwm_running = true;
    charger->get_internal_context().update_pwm_last_duty_cycle = 0.27;
    ctx.reinit_config = Charger::ReinitConfiguration{"CPStateF", 3000};
    charger->current_state(Charger::EvseState::Reinit);
    charger->run_state_machine();
    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"F"});
    EXPECT_FALSE(pwm_on());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
    ASSERT_TRUE(charger->get_internal_context().pwm_switched_off_at.has_value());

    // Reinit ends 2 s later with X1: the original switch-off time is kept
    pwm_off_since(std::chrono::milliseconds(2000));
    const auto backdated = charger->get_internal_context().pwm_switched_off_at.value();
    charger->get_internal_context().reinit_deadline = std::chrono::steady_clock::now();
    charger->run_state_machine();
    EXPECT_EQ(observed_cp_state_commands, (std::vector<std::string>{"F", "X1"}));
    EXPECT_NE(charger->current_state(), Charger::EvseState::Reinit);
    EXPECT_EQ(charger->get_internal_context().pwm_switched_off_at.value(), backdated);
    EXPECT_FALSE(pwm_on());
}

TEST_F(ChargerMinX1Test, CpStateEArmsTheTimer) {
    auto& ctx = charger->get_shared_context();
    ctx.pwm_running = true;
    charger->get_internal_context().update_pwm_last_duty_cycle = 0.27;
    charger->set_supports_cp_state_E(true);
    ctx.reinit_config = Charger::ReinitConfiguration{"CPStateE", 3000};
    charger->current_state(Charger::EvseState::Reinit);
    charger->run_state_machine();
    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"E"});
    EXPECT_FALSE(pwm_on());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
    ASSERT_TRUE(charger->get_internal_context().pwm_switched_off_at.has_value());

    // Reinit ends 2 s later with X1: the original switch-off time is kept
    pwm_off_since(std::chrono::milliseconds(2000));
    const auto backdated = charger->get_internal_context().pwm_switched_off_at.value();
    charger->get_internal_context().reinit_deadline = std::chrono::steady_clock::now();
    charger->run_state_machine();
    EXPECT_EQ(observed_cp_state_commands, (std::vector<std::string>{"E", "X1"}));
    EXPECT_NE(charger->current_state(), Charger::EvseState::Reinit);
    EXPECT_EQ(charger->get_internal_context().pwm_switched_off_at.value(), backdated);
    EXPECT_FALSE(pwm_on());
}

// ----------------------------------------------------------------------------
// tests for waiting on the connector lock confirmation in WaitingForAuthentication

struct ChargerConnectorLockTest : public ChargerDlinkErrorTest {
    using LockState = types::connector_lock::LockState;

    int hlc_plug_in_timeouts{0};
    int deauthorized_events{0};

    void SetUp() override {
        ChargerDlinkErrorTest::SetUp();
        connector_lock_confirmation_timeouts_raised = 0;
        connector_lock_confirmation_timeouts_cleared = 0;
        charger->signal_hlc_plug_in_timeout.connect([this]() { ++hlc_plug_in_timeouts; });
        charger->signal_simple_event.connect([this](types::evse_manager::SessionEventEnum e) {
            if (e == types::evse_manager::SessionEventEnum::Deauthorized) {
                ++deauthorized_events;
            }
        });
    }

    ConnectorLockConfirmation& lock() {
        return charger->get_connector_lock_confirmation();
    }

    void setup_plugged_in(int timeout_ms) {
        auto& ctx = charger->get_shared_context();
        auto& cfg = charger->get_config_context();
        cfg.charge_mode = Charger::ChargeMode::AC;
        cfg.ac_hlc_enabled = false;
        lock().set_timeout(std::chrono::milliseconds(timeout_ms));
        ctx.flag_ev_plugged_in = true;
        ctx.max_current_cable = 32.0f;
        ctx.session_active = true;
        ctx.flag_authorized = false;
        ctx.flag_transaction_active = false;
        ctx.current_state = Charger::EvseState::WaitingForAuthentication;
        charger->run_state_machine();
    }

    void authorize(bool pnc = false) {
        auto& ctx = charger->get_shared_context();
        ctx.flag_authorized = true;
        ctx.authorized_pnc = pnc;
        charger->run_state_machine();
    }

    // A lock command the lock did not confirm in time.
    void expired_lock_command() {
        lock().lock_commanded(std::chrono::steady_clock::now() - std::chrono::seconds(10));
    }

    void unplug_and_replug() {
        charger->process_event(CPEvent::CarUnplugged);
        charger->run_state_machine();
        charger->get_shared_context().shutdown_type = ShutdownType::None;
        charger->process_event(CPEvent::CarPluggedIn);
        charger->run_state_machine();
        // Idle resets the cable ampacity; the BSP stub does not report one.
        charger->get_shared_context().max_current_cable = 32.0f;
    }
};

TEST_F(ChargerConnectorLockTest, NoWaitWhenDisabled) {
    setup_plugged_in(0);

    authorize();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
}

TEST_F(ChargerConnectorLockTest, WaitsForLockBeforeStartingTransaction) {
    setup_plugged_in(5000);

    authorize();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_FALSE(charger->get_shared_context().flag_transaction_active);
}

TEST_F(ChargerConnectorLockTest, ContinuesOnceLocked) {
    setup_plugged_in(5000);
    authorize();

    lock().lock_state_reported(LockState::Locked);
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_TRUE(charger->get_shared_context().flag_transaction_active);
}

TEST_F(ChargerConnectorLockTest, NoWaitWhenAlreadyLocked) {
    setup_plugged_in(5000);
    lock().lock_state_reported(LockState::Locked);

    authorize();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
}

TEST_F(ChargerConnectorLockTest, LockStateIsKeptAcrossSessions) {
    setup_plugged_in(5000);
    lock().lock_state_reported(LockState::Locked);
    authorize();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);

    charger->process_event(CPEvent::CarUnplugged);
    charger->run_state_machine();
    charger->run_state_machine();

    setup_plugged_in(5000);
    authorize();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
}

TEST_F(ChargerConnectorLockTest, LockedBeforeUnlockCommandDoesNotConfirmTheNextLock) {
    setup_plugged_in(5000);
    lock().lock_state_reported(LockState::Locked);
    lock().unlock_commanded();
    lock().lock_commanded();

    authorize();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_FALSE(charger->get_shared_context().flag_transaction_active);
}

TEST_F(ChargerConnectorLockTest, PncAuthorizationWaitsForLock) {
    setup_plugged_in(5000);

    authorize(true);

    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_FALSE(charger->get_shared_context().flag_transaction_active);
}

TEST_F(ChargerConnectorLockTest, NoWaitInDcMode) {
    Charger::SetupConfig cfg;
    cfg.charge_mode = Charger::ChargeMode::DC;
    cfg.connector_lock_confirmation_timeout_ms = 5000;
    charger->setup(cfg);

    EXPECT_TRUE(lock().confirmed());

    cfg.charge_mode = Charger::ChargeMode::AC;
    charger->setup(cfg);

    EXPECT_FALSE(lock().confirmed());
}

TEST_F(ChargerConnectorLockTest, TimeoutEndsTheAuthorizationOnce) {
    setup_plugged_in(5000);
    expired_lock_command();

    authorize();

    EXPECT_EQ(connector_lock_confirmation_timeouts_raised, 1);
    EXPECT_EQ(hlc_plug_in_timeouts, 0);
    EXPECT_EQ(deauthorized_events, 1);
    EXPECT_FALSE(charger->get_shared_context().flag_authorized);
    EXPECT_FALSE(charger->get_shared_context().flag_transaction_active);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);

    charger->run_state_machine();
    EXPECT_EQ(connector_lock_confirmation_timeouts_raised, 1);
    EXPECT_EQ(deauthorized_events, 1);

    // The raised error shuts the session down, so a late confirmation or a repeated authorization does not resume it.
    charger->get_shared_context().shutdown_type = ShutdownType::ErrorShutdown;
    lock().lock_state_reported(LockState::Locked);
    authorize();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Finished);
    EXPECT_FALSE(charger->get_shared_context().flag_transaction_active);
    EXPECT_EQ(connector_lock_confirmation_timeouts_cleared, 0);
}

TEST_F(ChargerConnectorLockTest, LockCommandTimesOutWithoutAuthorization) {
    setup_plugged_in(5000);
    expired_lock_command();

    charger->run_state_machine();

    EXPECT_EQ(connector_lock_confirmation_timeouts_raised, 1);
    EXPECT_EQ(deauthorized_events, 0);
}

TEST_F(ChargerConnectorLockTest, SecondSessionTimesOutWithoutAuthorization) {
    setup_plugged_in(5000);
    expired_lock_command();
    authorize();
    ASSERT_EQ(connector_lock_confirmation_timeouts_raised, 1);
    charger->get_shared_context().shutdown_type = ShutdownType::ErrorShutdown;
    charger->run_state_machine();
    lock().unlock_commanded();

    unplug_and_replug();
    EXPECT_GE(connector_lock_confirmation_timeouts_cleared, 1);
    expired_lock_command();
    charger->run_state_machine();

    EXPECT_EQ(connector_lock_confirmation_timeouts_raised, 2);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
}

TEST_F(ChargerConnectorLockTest, LateLockedOutsideSessionClearsTheError) {
    setup_plugged_in(5000);
    expired_lock_command();
    charger->run_state_machine();
    ASSERT_EQ(connector_lock_confirmation_timeouts_raised, 1);
    charger->get_shared_context().session_active = false;

    lock().lock_state_reported(LockState::Locked);
    charger->run_state_machine();

    EXPECT_EQ(connector_lock_confirmation_timeouts_cleared, 1);
}

TEST_F(ChargerConnectorLockTest, TimeoutOutsideSessionSurvivesTheErrorShutdown) {
    auto& ctx = charger->get_shared_context();
    lock().set_timeout(std::chrono::milliseconds(5000));
    ctx.current_state = Charger::EvseState::Idle;
    ctx.session_active = false;
    ctx.flag_ev_plugged_in = false;
    expired_lock_command();
    charger->run_state_machine();
    ASSERT_EQ(connector_lock_confirmation_timeouts_raised, 1);

    // As the error handling does for the raised error: Idle initializes again.
    ctx.shutdown_type = ShutdownType::ErrorShutdown;
    charger->run_state_machine();

    EXPECT_EQ(connector_lock_confirmation_timeouts_cleared, 0);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);
}

TEST_F(ChargerConnectorLockTest, UnplugClearsTheError) {
    setup_plugged_in(5000);
    expired_lock_command();
    charger->run_state_machine();
    ASSERT_EQ(connector_lock_confirmation_timeouts_raised, 1);

    charger->process_event(CPEvent::CarUnplugged);

    EXPECT_GE(connector_lock_confirmation_timeouts_cleared, 1);
}

TEST_F(ChargerConnectorLockTest, TimeoutOutsideWaitingForAuthenticationEndsTheAuthorization) {
    setup_plugged_in(5000);
    auto& ctx = charger->get_shared_context();
    ctx.flag_authorized = true;
    // A data link error moves a waiting session through T_step_EF.
    ctx.current_state = Charger::EvseState::T_step_EF;
    expired_lock_command();

    charger->run_state_machine();

    EXPECT_EQ(connector_lock_confirmation_timeouts_raised, 1);
    EXPECT_EQ(deauthorized_events, 1);
    EXPECT_FALSE(ctx.flag_authorized);
}

TEST_F(ChargerConnectorLockTest, TimeoutBeforePlugInKeepsTheAuthorization) {
    auto& ctx = charger->get_shared_context();
    lock().set_timeout(std::chrono::milliseconds(5000));
    ctx.current_state = Charger::EvseState::Idle;
    ctx.flag_ev_plugged_in = false;
    ctx.flag_authorized = true;
    expired_lock_command();

    charger->run_state_machine();

    EXPECT_EQ(connector_lock_confirmation_timeouts_raised, 1);
    EXPECT_EQ(deauthorized_events, 0);
    EXPECT_TRUE(ctx.flag_authorized);
}

// ----------------------------------------------------------------------------
// Retry after a soft over current error (basic AC charging)
// The error is cleared after soft_over_current_retry_timeout_s for at most
// soft_over_current_max_retries times per plug-in, ChargingPausedEVSE then
// resumes on its own.

struct ChargerOverCurrentRetryTest : public ChargerMinX1Test {
    void SetUp() override {
        ChargerMinX1Test::SetUp();
        observed_overcurrent_raises = 0;
        observed_overcurrent_clears = 0;
        charger->get_config_context().soft_over_current_max_retries = 2;
        charger->get_config_context().soft_over_current_retry_timeout_s = 30;
    }

    // Charging with more current than signalled for longer than soft_over_current_timeout_ms
    void raise_over_current() {
        auto& ctx = charger->get_shared_context();
        ctx.iec_allow_close_contactor = true;
        ctx.contactor_open = false;
        charger->set_current_drawn_by_vehicle(40., 40., 40.);
        charger->get_internal_context().over_current = true;
        charger->get_internal_context().last_over_current_event =
            std::chrono::steady_clock::now() - std::chrono::seconds(10);
        charger->current_state(Charger::EvseState::Charging);
        charger->run_state_machine();
    }

    // What the error thread and the BSP do in response to the raised error
    void shut_down_into_paused_evse() {
        auto& ctx = charger->get_shared_context();
        ctx.shutdown_type = ShutdownType::EmergencyShutdown;
        charger->run_state_machine();
        ctx.contactor_open = true;
        ctx.iec_allow_close_contactor = false;
        charger->set_current_drawn_by_vehicle(0., 0., 0.);
        charger->run_state_machine();
    }

    void over_current_shutdown() {
        raise_over_current();
        shut_down_into_paused_evse();
        ASSERT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);
    }

    void expire_retry_timeout() {
        ASSERT_TRUE(charger->get_internal_context().over_current_retry_deadline.has_value());
        charger->get_internal_context().over_current_retry_deadline = std::chrono::steady_clock::now();
    }

    // What the error thread does once the error is cleared
    void all_errors_cleared() {
        charger->get_shared_context().shutdown_type = ShutdownType::None;
    }
};

TEST_F(ChargerOverCurrentRetryTest, OverCurrentStopsChargingWithPwmOff) {
    raise_over_current();
    EXPECT_GE(observed_overcurrent_raises, 1);
    EXPECT_TRUE(charger->get_internal_context().over_current_retry_pending);

    shut_down_into_paused_evse();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);
    EXPECT_FALSE(pwm_on());
    EXPECT_EQ(observed_overcurrent_clears, 0);
}

TEST_F(ChargerOverCurrentRetryTest, DisabledByDefaultErrorStaysUntilUnplug) {
    charger->get_config_context().soft_over_current_max_retries = 0;
    over_current_shutdown();

    charger->run_state_machine();
    EXPECT_FALSE(charger->get_internal_context().over_current_retry_deadline.has_value());
    EXPECT_EQ(observed_overcurrent_clears, 0);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);
}

TEST_F(ChargerOverCurrentRetryTest, ErrorIsClearedOnlyAfterTheRetryTimeout) {
    over_current_shutdown();

    const auto deadline = charger->get_internal_context().over_current_retry_deadline;
    ASSERT_TRUE(deadline.has_value());
    const auto remaining = deadline.value() - std::chrono::steady_clock::now();
    EXPECT_GT(remaining, std::chrono::seconds(29));
    EXPECT_LE(remaining, std::chrono::seconds(30));

    charger->run_state_machine();
    EXPECT_EQ(observed_overcurrent_clears, 0);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);

    expire_retry_timeout();
    charger->run_state_machine();
    EXPECT_EQ(observed_overcurrent_clears, 1);
    // still paused until the error handling reports that no error is left
    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);
    EXPECT_FALSE(pwm_on());
}

TEST_F(ChargerOverCurrentRetryTest, RetryCountsOnceChargingResumes) {
    over_current_shutdown();
    expire_retry_timeout();
    charger->run_state_machine();
    ASSERT_EQ(observed_overcurrent_clears, 1);

    // another blocking error keeps charging suspended
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);
    EXPECT_EQ(charger->get_internal_context().over_current_retries, 0);

    all_errors_cleared();
    pwm_off_since(std::chrono::seconds(30));
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_EQ(charger->get_internal_context().over_current_retries, 1);
}

// IEC 61851-1:2017 (text after Table A.5): without a fault in the EV supply equipment, X1 and not F signals that no
// energy is delivered
TEST_F(ChargerOverCurrentRetryTest, NoStateFIsSignalled) {
    ASSERT_EQ(charger->get_config_context().state_F_after_fault_ms, 300);
    over_current_shutdown();
    charger->run_state_machine();
    EXPECT_FALSE(charger->get_internal_context().cp_state_F_active);

    expire_retry_timeout();
    charger->run_state_machine();
    EXPECT_EQ(observed_overcurrent_clears, 1);

    all_errors_cleared();
    pwm_off_since(std::chrono::seconds(30));
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_EQ(std::count(observed_cp_state_commands.begin(), observed_cp_state_commands.end(), "F"), 0);
}

TEST_F(ChargerOverCurrentRetryTest, RetryEnablesPwmAgain) {
    over_current_shutdown();
    expire_retry_timeout();
    charger->run_state_machine();
    ASSERT_EQ(observed_overcurrent_clears, 1);

    all_errors_cleared();
    pwm_off_since(std::chrono::seconds(30));
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_TRUE(pwm_on());

    // EV requests power again
    charger->get_shared_context().iec_allow_close_contactor = true;
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Charging);
}

TEST_F(ChargerOverCurrentRetryTest, OverCurrentAfterRetryGetsTheFullTolerance) {
    over_current_shutdown();
    expire_retry_timeout();
    charger->run_state_machine();
    all_errors_cleared();
    pwm_off_since(std::chrono::seconds(30));
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    const int raises_before = observed_overcurrent_raises;

    // The EV draws too much again right away: soft_over_current_timeout_ms starts anew
    charger->get_shared_context().iec_allow_close_contactor = true;
    charger->set_current_drawn_by_vehicle(40., 40., 40.);
    charger->run_state_machine();
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Charging);
    EXPECT_TRUE(charger->get_internal_context().over_current);
    EXPECT_EQ(observed_overcurrent_raises, raises_before);
}

TEST_F(ChargerOverCurrentRetryTest, StaysSuspendedOnceRetriesAreUsedUp) {
    for (int retry = 1; retry <= 2; ++retry) {
        over_current_shutdown();
        expire_retry_timeout();
        charger->run_state_machine();
        ASSERT_EQ(observed_overcurrent_clears, retry);
        all_errors_cleared();
        pwm_off_since(std::chrono::seconds(30));
        charger->run_state_machine();
        ASSERT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    }

    over_current_shutdown();
    charger->run_state_machine();
    EXPECT_FALSE(charger->get_internal_context().over_current_retry_deadline.has_value());
    EXPECT_EQ(observed_overcurrent_clears, 2);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);
    EXPECT_FALSE(pwm_on());
}

TEST_F(ChargerOverCurrentRetryTest, UnplugResetsTheRetryCounter) {
    over_current_shutdown();
    expire_retry_timeout();
    charger->run_state_machine();
    all_errors_cleared();
    pwm_off_since(std::chrono::seconds(30));
    charger->run_state_machine();
    ASSERT_EQ(charger->get_internal_context().over_current_retries, 1);
    over_current_shutdown();
    ASSERT_TRUE(charger->get_internal_context().over_current_retry_deadline.has_value());

    charger->current_state(Charger::EvseState::Idle);
    charger->run_state_machine();
    EXPECT_EQ(charger->get_internal_context().over_current_retries, 0);
    EXPECT_FALSE(charger->get_internal_context().over_current_retry_pending);
    EXPECT_FALSE(charger->get_internal_context().over_current_retry_deadline.has_value());
}

TEST_F(ChargerOverCurrentRetryTest, UnplugResetsTheOverCurrentDetection) {
    charger->get_config_context().soft_over_current_max_retries = 0;
    over_current_shutdown();
    charger->get_internal_context().over_current = true;

    charger->current_state(Charger::EvseState::Idle);
    charger->run_state_machine();
    EXPECT_FALSE(charger->get_internal_context().over_current);
}

TEST_F(ChargerOverCurrentRetryTest, NoRetryForAnHlcSession) {
    charger->get_shared_context().hlc_charging_active = true;
    raise_over_current();
    EXPECT_GE(observed_overcurrent_raises, 1);
    EXPECT_FALSE(charger->get_internal_context().over_current_retry_pending);

    charger->current_state(Charger::EvseState::ChargingPausedEVSE);
    charger->get_shared_context().shutdown_type = ShutdownType::EmergencyShutdown;
    charger->run_state_machine();
    EXPECT_FALSE(charger->get_internal_context().over_current_retry_deadline.has_value());
    EXPECT_EQ(observed_overcurrent_clears, 0);
}

// ----------------------------------------------------------------------------
// IECStateMachine stub
IECStateMachine::IECStateMachine(const std::unique_ptr<evse_board_supportIntf>& r_bsp_, bool lock_connector_in_state_b_,
                                 bool use_authorized_, bool keep_cable_locked_, int keep_cable_locked_lock_delay_ms_) :
    r_bsp(r_bsp_) {
}
void IECStateMachine::process_bsp_event(const types::board_support_common::BspEvent& bsp_event) {
}
void IECStateMachine::allow_power_on(bool value, types::evse_board_support::Reason reason) {
}

std::optional<double> IECStateMachine::read_pp_ampacity() {
    return std::nullopt;
}
void IECStateMachine::switch_three_phases_while_charging(bool n) {
}
void IECStateMachine::setup(bool has_ventilation) {
}

void IECStateMachine::set_overcurrent_limit(double amps) {
}

void IECStateMachine::set_pwm(double value) {
}
void IECStateMachine::set_cp_state_X1() {
    observed_cp_state_commands.emplace_back("X1");
}

void IECStateMachine::set_cp_state_E() {
    observed_cp_state_commands.emplace_back("E");
}

void IECStateMachine::set_cp_state_F() {
    observed_cp_state_commands.emplace_back("F");
}

void IECStateMachine::enable(bool en) {
}

void IECStateMachine::connector_force_unlock() {
}

void IECStateMachine::set_authorized(bool a) {
}

const std::string cpevent_to_string(CPEvent e) {
    switch (e) {
    case CPEvent::CarPluggedIn:
        return "CarPluggedIn";
    case CPEvent::CarRequestedPower:
        return "CarRequestedPower";
    case CPEvent::PowerOn:
        return "PowerOn";
    case CPEvent::PowerOff:
        return "PowerOff";
    case CPEvent::CarRequestedStopPower:
        return "CarRequestedStopPower";
    case CPEvent::CarUnplugged:
        return "CarUnplugged";
    case CPEvent::EFtoBCD:
        return "EFtoBCD";
    case CPEvent::BCDtoEF:
        return "BCDtoEF";
    case CPEvent::BCDtoE:
        return "BCDtoE";
    }
    throw std::out_of_range("No known string conversion for provided enum of type CPEvent");
}

// ----------------------------------------------------------------------------
//  ErrorHandling stub
ErrorHandling::ErrorHandling(const std::unique_ptr<evse_board_supportIntf>& r_bsp,
                             const std::vector<std::unique_ptr<ISO15118_chargerIntf>>& r_hlc,
                             const std::vector<std::unique_ptr<connector_lockIntf>>& r_connector_lock,
                             const std::vector<std::unique_ptr<ac_rcdIntf>>& r_ac_rcd,
                             const std::unique_ptr<evse_managerImplBase>& _p_evse,
                             const std::vector<std::unique_ptr<isolation_monitorIntf>>& _r_imd,
                             const std::vector<std::unique_ptr<power_supply_DCIntf>>& _r_powersupply,
                             const std::vector<std::unique_ptr<powermeterIntf>>& _r_powermeter,
                             const std::vector<std::unique_ptr<slacIntf>>& _r_slac,
                             const std::vector<std::unique_ptr<over_voltage_monitorIntf>>& _r_over_voltage_monitor,
                             bool _inoperative_error_use_vendor_id) :
    r_bsp(r_bsp),
    r_hlc(r_hlc),
    r_connector_lock(r_connector_lock),
    r_ac_rcd(r_ac_rcd),
    p_evse(p_evse),
    r_imd(_r_imd),
    r_powersupply(r_powersupply),
    r_powermeter(_r_powermeter),
    r_slac(_r_slac),
    r_over_voltage_monitor(_r_over_voltage_monitor),
    inoperative_error_use_vendor_id(_inoperative_error_use_vendor_id) {
}

void ErrorHandling::raise_overcurrent_error(const std::string& description) {
    ++observed_overcurrent_raises;
}
void ErrorHandling::clear_overcurrent_error() {
    ++observed_overcurrent_clears;
}

void ErrorHandling::raise_over_voltage_error(Everest::error::Severity severity, const std::string& description) {
}
void ErrorHandling::clear_over_voltage_error() {
}

void ErrorHandling::raise_internal_error(const std::string& description) {
}
void ErrorHandling::clear_internal_error() {
}

void ErrorHandling::raise_authorization_timeout_error(const std::string& description) {
}
void ErrorHandling::clear_authorization_timeout_error() {
}

void ErrorHandling::raise_connector_lock_confirmation_timeout_error(const std::string& description) {
    ++connector_lock_confirmation_timeouts_raised;
}
void ErrorHandling::clear_connector_lock_confirmation_timeout_error() {
    ++connector_lock_confirmation_timeouts_cleared;
}

void ErrorHandling::raise_powermeter_transaction_start_failed_error(const std::string& description) {
}
void ErrorHandling::clear_powermeter_transaction_start_failed_error() {
}

void ErrorHandling::raise_isolation_resistance_fault(const std::string& description, const std::string& sub_type) {
}
void ErrorHandling::clear_isolation_resistance_fault(const std::string& sub_type) {
}

void ErrorHandling::raise_cable_check_fault(const std::string& description) {
}
void ErrorHandling::clear_cable_check_fault() {
}
void ErrorHandling::clear_voltage_plausibility_fault() {
}

// ----------------------------------------------------------------------------
// SessionLog stub
SessionLog::SessionLog() {
}
SessionLog::~SessionLog() {
}

void SessionLog::setPath(const std::string& path) {
}
void SessionLog::setMqtt(const std::function<void(const nlohmann::json& data)>& mqtt_provider) {
}
void SessionLog::enable() {
}
std::optional<std::filesystem::path> SessionLog::startSession(const std::string& suffix_string) {
    return {};
}
void SessionLog::stopSession() {
}

void SessionLog::car(bool iso15118, const std::string& msg) {
}
void SessionLog::car(bool iso15118, const std::string& msg, const std::string& xml, const std::string& xml_hex,
                     const std::string& xml_base64, const std::string& json_str) {
}

void SessionLog::evse(bool iso15118, const std::string& msg) {
}
void SessionLog::evse(bool iso15118, const std::string& msg, const std::string& xml, const std::string& xml_hex,
                      const std::string& xml_base64, const std::string& json_str) {
}

void SessionLog::xmlOutput(bool e) {
}

void SessionLog::sys(const std::string& msg) {
}

SessionLog session_log;

} // namespace module

// DC current demand: the EVSE limits are re-applied to the power supply periodically, and at once on request.
struct ChargerDcEnforceLimitsTest : public ChargerTest {
    std::unique_ptr<evse_board_supportIntf> bsp_if;
    int enforce_count{0};

    void SetUp() override {
        charger_bsp = std::make_unique<IECStateMachine>(bsp_if, true, false, false, 0);
        ChargerTest::SetUp();
        charger->signal_dc_enforce_target_limits.connect([this](const auto&) { ++enforce_count; });
        charger->get_config_context().charge_mode = Charger::ChargeMode::DC;
        auto& ctx = charger->get_shared_context();
        ctx.current_state = Charger::EvseState::Charging;
        ctx.session_active = true;
        ctx.flag_ev_plugged_in = true;
        ctx.flag_transaction_active = true;
        ctx.flag_authorized = true;
        ctx.iec_allow_close_contactor = true;
        ctx.hlc_charging_active = true;
        ctx.contactor_open = false;
        ctx.max_current_valid_until = std::chrono::steady_clock::now() + std::chrono::hours(1);
        ctx.current_evse_max_limits.evse_maximum_current_limit = 100.;
        ctx.current_evse_max_limits.evse_maximum_power_limit = 50000.;
        charger->reset_dc_enforce_target_limits_timer();
    }
};

TEST_F(ChargerDcEnforceLimitsTest, PeriodicEnforcementWaitsForTheInterval) {
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Charging);
    EXPECT_EQ(enforce_count, 0);
}

TEST_F(ChargerDcEnforceLimitsTest, RequestedEnforcementFiresOnTheNextIterationOnce) {
    charger->request_dc_enforce_target_limits();

    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Charging);
    EXPECT_EQ(enforce_count, 1);

    charger->run_state_machine();
    EXPECT_EQ(enforce_count, 1);
}

// Finished stops the powermeter transaction, but not while welding detection holds the meter.
struct ChargerTransactionStopTest : public ChargerTest {
    std::unique_ptr<evse_board_supportIntf> bsp_if;
    std::vector<std::unique_ptr<kvsIntf>> kvs;

    void SetUp() override {
        charger_bsp = std::make_unique<IECStateMachine>(bsp_if, true, false, false, 0);
        charger_store = std::make_unique<PersistentStore>(kvs, "EVSETEST");
        ChargerTest::SetUp();
    }

    void finished_with_open_transaction() {
        auto& ctx = charger->get_shared_context();
        ctx.current_state = Charger::EvseState::Finished;
        ctx.session_active = true;
        ctx.flag_ev_plugged_in = true;
        ctx.flag_transaction_active = true;
    }
};

TEST_F(ChargerTransactionStopTest, FinishedStopsTheTransactionAtOnceWithoutAHold) {
    finished_with_open_transaction();

    charger->run_state_machine();

    EXPECT_FALSE(charger->get_shared_context().flag_transaction_active);
    EXPECT_EQ(last_event, SessionEventEnum::ChargingFinished);
}

TEST_F(ChargerTransactionStopTest, FinishedWaitsForWeldingDetectionBeforeStoppingTheTransaction) {
    bool welding_detection_running = true;
    charger->set_transaction_stop_hold([&welding_detection_running] { return welding_detection_running; });
    finished_with_open_transaction();

    charger->run_state_machine();
    EXPECT_TRUE(charger->get_shared_context().flag_transaction_active);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Finished);

    welding_detection_running = false;
    charger->run_state_machine();
    EXPECT_FALSE(charger->get_shared_context().flag_transaction_active);
    EXPECT_EQ(last_event, SessionEventEnum::ChargingFinished);
}

TEST_F(ChargerTransactionStopTest, UnplugStopsTheTransactionDespiteTheHold) {
    charger->set_transaction_stop_hold([] { return true; });
    finished_with_open_transaction();
    charger->run_state_machine();
    EXPECT_TRUE(charger->get_shared_context().flag_transaction_active);

    charger->get_shared_context().flag_ev_plugged_in = false;
    charger->run_state_machine();
    EXPECT_FALSE(charger->get_shared_context().flag_transaction_active);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);
}

// ----------------------------------------------------------------------------
// Resuming a transaction left open by the previous run

namespace {

struct ChargerResumeTest : public ChargerTest {
    // never dereferenced: the IECStateMachine used here is the no-op stub
    std::unique_ptr<evse_board_supportIntf> bsp_if;
    stub::StoreAdapterStub adapter;

    std::vector<SessionEventEnum> simple_events;
    int sessions_started{0};
    int transactions_started{0};
    std::vector<std::string> transactions_resumed;
    std::optional<types::powermeter::Powermeter> resumed_start_meter_value;
    std::optional<std::string> resumed_started_at;
    std::vector<std::string> finished_session_ids;
    std::vector<StopTransactionReason> transactions_finished;
    std::vector<bool> finished_from_previous_run;
    std::vector<std::optional<std::string>> finished_end_times;
    std::vector<bool> resumed_paused_by_evse;
    std::vector<InterruptedMeterTransaction> resumed_meter_transactions;
    std::vector<std::optional<types::units_signed::SignedMeterValue>> finished_signed_meter_values;

    void SetUp() override {
        charger_bsp = std::make_unique<IECStateMachine>(bsp_if, true, false, false, 0);
        charger_kvs.push_back(std::make_unique<kvsIntf>(&adapter, Requirement{"store", 0}, "EVSETEST", std::nullopt));
        charger_powermeter_billing.push_back(std::make_unique<powermeterIntf>(
            &adapter, Requirement{"powermeter_car_side", 0}, "EVSETEST", std::nullopt));
        charger_store =
            std::make_unique<PersistentStore>(charger_kvs, "EVSETEST", "boot-2", PersistentStore::Writes::Immediate);
        ChargerTest::SetUp();
        charger->signal_simple_event.connect([this](SessionEventEnum e) { simple_events.push_back(e); });
        charger->signal_session_started_event.connect(
            [this](StartSessionReason, std::optional<types::authorization::ProvidedIdToken>) { ++sessions_started; });
        charger->signal_transaction_started_event.connect(
            [this](types::authorization::ProvidedIdToken) { ++transactions_started; });
        charger->signal_transaction_finished_event.connect(
            [this](StopTransactionReason reason, std::optional<types::authorization::ProvidedIdToken>) {
                transactions_finished.push_back(reason);
                finished_session_ids.push_back(charger->get_session_id());
                finished_from_previous_run.push_back(charger->is_finishing_unresumed_transaction());
                finished_end_times.push_back(charger->get_unresumed_transaction_end_time());
                finished_signed_meter_values.push_back(charger->get_stop_signed_meter_value());
            });
        charger->signal_transaction_resumed_event.connect([this](const StoredTransaction& transaction,
                                                                 bool paused_by_evse,
                                                                 const InterruptedMeterTransaction& interrupted) {
            resumed_paused_by_evse.push_back(paused_by_evse);
            resumed_meter_transactions.push_back(interrupted);
            resumed_start_meter_value = transaction.start_meter_value;
            resumed_started_at = transaction.transaction_started_at;
            ASSERT_TRUE(transaction.id_token.has_value());
            transactions_resumed.push_back(transaction.id_token->hash);
            // consumers read the session ID when they receive the event
            EXPECT_EQ(charger->get_session_id(), "stored-session");
            // the start OCMF of a resumed transaction comes from the power meter at the stop
            EXPECT_FALSE(charger->get_start_signed_meter_value().has_value());
        });
    }

    static types::authorization::ProvidedIdToken token(types::authorization::AuthorizationType type) {
        types::authorization::ProvidedIdToken provided;
        provided.id_token.value = "STORED_TOKEN";
        provided.id_token.type = types::authorization::IdTokenType::ISO14443;
        provided.authorization_type = type;
        return provided;
    }

    static StoredTransaction
    stored(types::authorization::AuthorizationType type = types::authorization::AuthorizationType::RFID) {
        StoredTransaction transaction;
        transaction.session_uuid = "stored-session";
        transaction.id_token = to_stored_id_token(token(type));
        types::powermeter::Powermeter meter;
        meter.timestamp = "2026-11-24T10:00:00.000Z";
        meter.energy_Wh_import.total = 1234.0F;
        transaction.start_meter_value = meter;
        transaction.transaction_started_at = "2026-11-24T10:00:00.000Z";
        transaction.boot_id = "boot-1";
        return transaction;
    }

    void prepare(const StoredTransaction& transaction) {
        charger_store->store_transaction(transaction);
        charger->prepare_resume(transaction, std::chrono::milliseconds(10000));
        adapter.stored_keys.clear();
    }

    void plug_in() {
        auto& ctx = charger->get_shared_context();
        ctx.flag_ev_plugged_in = true;
        ctx.current_state = Charger::EvseState::WaitingForAuthentication;
        charger->run_state_machine();
    }

    // as the main loop does, until the session has reached the given state
    void run_until(Charger::EvseState state) {
        charger->get_shared_context().max_current_cable = 32.0F;
        for (int i = 0; i < 10 and charger->get_shared_context().current_state != state; ++i) {
            charger->run_state_machine();
        }
    }

    // a resumed transaction whose random delay draws the given value
    void resume_with_random_delay(std::chrono::seconds delay) {
        charger->draw_random_delay = [delay](std::chrono::seconds) { return delay; };
        auto transaction = stored();
        transaction.random_delay_range = std::chrono::seconds(60);
        prepare(transaction);
        plug_in();
    }

    // as the main loop does: decide under the state machine lock, finish the transaction outside it
    void run_resume_deadline(std::chrono::time_point<std::chrono::steady_clock> now) {
        const auto expired = charger->check_resume_deadline(now);
        if (expired.has_value()) {
            charger->finish_unresumed_transaction(expired.value());
        }
    }

    void start_new_transaction() {
        auto& ctx = charger->get_shared_context();
        ctx.session_uuid = "new-session";
        ctx.id_token = token(types::authorization::AuthorizationType::RFID);
        ASSERT_TRUE(charger->start_transaction());
        ctx.flag_transaction_active = true;
    }
};

TEST_F(ChargerResumeTest, PlugInContinuesTheStoredTransaction) {
    prepare(stored());
    plug_in();

    const auto& ctx = charger->get_shared_context();
    EXPECT_EQ(ctx.session_uuid, "stored-session");
    EXPECT_TRUE(ctx.id_token.id_token.value.empty());
    EXPECT_EQ(ctx.id_token.id_token.type, types::authorization::IdTokenType::ISO14443);
    EXPECT_TRUE(ctx.session_active);
    EXPECT_TRUE(ctx.flag_authorized);
    EXPECT_FALSE(ctx.authorized_pnc);
    EXPECT_TRUE(ctx.flag_transaction_active);
    EXPECT_FALSE(ctx.start_signed_meter_value.has_value());

    EXPECT_EQ(sessions_started, 0);
    EXPECT_EQ(transactions_started, 0);
    EXPECT_EQ(transactions_resumed, std::vector<std::string>{everest::helpers::id_token_match_hash("STORED_TOKEN")});
    ASSERT_TRUE(resumed_start_meter_value.has_value());
    EXPECT_FLOAT_EQ(resumed_start_meter_value->energy_Wh_import.total, 1234.0F);
    EXPECT_EQ(resumed_started_at, "2026-11-24T10:00:00.000Z");
    EXPECT_TRUE(transactions_finished.empty());
    // one meter transaction per part of the transaction
    EXPECT_EQ(adapter.meter_stopped, std::vector<std::string>{"stored-session"});
    EXPECT_EQ(adapter.meter_started, std::vector<std::string>{"stored-session"});
    EXPECT_EQ(resumed_paused_by_evse, std::vector<bool>{false});
    EXPECT_NE(std::find(simple_events.begin(), simple_events.end(), SessionEventEnum::Authorized), simple_events.end());
    EXPECT_EQ(std::find(simple_events.begin(), simple_events.end(), SessionEventEnum::AuthRequired),
              simple_events.end());
    EXPECT_FALSE(charger->get_internal_context().pending_resume.has_value());
}

// The new ISO 15118 session offers external payment only, so the EV must find the EVSE authorised for EIM.
TEST_F(ChargerResumeTest, PlugAndChargeTransactionResumesAuthorizedForEim) {
    prepare(stored(types::authorization::AuthorizationType::PlugAndCharge));
    plug_in();
    EXPECT_FALSE(charger->get_shared_context().authorized_pnc);
    EXPECT_TRUE(charger->get_shared_context().flag_authorized);
    EXPECT_TRUE(charger->get_authorized_eim());
}

TEST_F(ChargerResumeTest, AcHlcResumeKeepsFivePercentPwm) {
    auto& config = charger->get_config_context();
    config.charge_mode = Charger::ChargeMode::AC;
    config.ac_hlc_enabled = true;
    config.ac_hlc_use_5percent = true;
    config.ac_enforce_hlc = false;
    config.sleep_before_enabling_pwm_hlc_mode_ms = 0;
    prepare(stored());
    plug_in();
    EXPECT_TRUE(charger->get_hlc_use_5percent_current_session());
}

TEST_F(ChargerResumeTest, ResumeKeepsTheStoredRecordForTheCurrentRun) {
    prepare(stored());
    plug_in();
    PersistentStore reloaded(charger_kvs, "EVSETEST", "boot-3");
    const auto record = reloaded.get_transaction();
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(record->session_uuid, "stored-session");
    EXPECT_EQ(record->boot_id, "boot-2");
    EXPECT_FALSE(record->clean_shutdown);
}

TEST_F(ChargerResumeTest, PrepareMarksTheRecordAsCurrentRun) {
    auto transaction = stored();
    transaction.clean_shutdown = true;
    charger_store->store_transaction(transaction);
    adapter.values["EVSETEST_session"]["clean_shutdown"] = true;
    adapter.values["EVSETEST_session"]["boot_id"] = "boot-1";
    charger->prepare_resume(transaction, std::chrono::milliseconds(10000));
    PersistentStore reloaded(charger_kvs, "EVSETEST", "boot-3");
    const auto record = reloaded.get_transaction();
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(record->boot_id, "boot-2");
    EXPECT_FALSE(record->clean_shutdown);
}

TEST_F(ChargerResumeTest, NoEvBeforeTheDeadlineEndsTheTransactionWithPowerLoss) {
    prepare(stored());
    const auto t0 = std::chrono::steady_clock::now();
    charger->arm_resume_deadline(t0);

    run_resume_deadline(t0 + std::chrono::seconds(9));
    EXPECT_TRUE(transactions_finished.empty());
    EXPECT_TRUE(adapter.meter_stopped.empty());

    run_resume_deadline(t0 + std::chrono::seconds(11));
    ASSERT_EQ(transactions_finished.size(), 1);
    EXPECT_EQ(transactions_finished.front(), StopTransactionReason::PowerLoss);
    EXPECT_EQ(finished_session_ids, std::vector<std::string>{"stored-session"});
    EXPECT_TRUE(charger->get_session_id().empty());
    ASSERT_FALSE(adapter.meter_stopped.empty());
    EXPECT_EQ(adapter.meter_stopped.front(), "stored-session");
    // the handlers leave the log and protocol of a session started meanwhile alone
    EXPECT_EQ(finished_from_previous_run, std::vector<bool>{true});
    EXPECT_FALSE(charger->is_finishing_unresumed_transaction());
    EXPECT_FALSE(charger_store->get_transaction().has_value());
    EXPECT_FALSE(charger->get_internal_context().pending_resume.has_value());

    // later plug-ins start a session of their own
    plug_in();
    EXPECT_NE(charger->get_shared_context().session_uuid, "stored-session");
    EXPECT_EQ(sessions_started, 1);
    EXPECT_TRUE(transactions_resumed.empty());
}

TEST_F(ChargerResumeTest, NoEvBeforeTheDeadlineEndsTheTransactionWithTheReasonOfTheRestart) {
    charger_store->store_transaction(stored());
    charger->prepare_resume(stored(), std::chrono::milliseconds(10000), StopTransactionReason::Reboot);
    const auto t0 = std::chrono::steady_clock::now();
    charger->arm_resume_deadline(t0);

    run_resume_deadline(t0 + std::chrono::seconds(11));
    ASSERT_EQ(transactions_finished.size(), 1);
    EXPECT_EQ(transactions_finished.front(), StopTransactionReason::Reboot);
}

TEST_F(ChargerResumeTest, CleanupEndsTheStoredTransactionWithTheGivenReason) {
    charger_store->store_transaction(stored());
    charger->cleanup_transactions_on_startup(StopTransactionReason::Reboot);
    ASSERT_EQ(transactions_finished.size(), 1);
    EXPECT_EQ(transactions_finished.front(), StopTransactionReason::Reboot);
    EXPECT_EQ(finished_session_ids, std::vector<std::string>{"stored-session"});
}

// e.g. a reset that follows the stop before the transaction has ended
TEST_F(ChargerResumeTest, TransactionWithARequestedStopEndsWithItsReasonAfterARestart) {
    start_new_transaction();
    types::evse_manager::StopTransactionRequest request;
    request.reason = StopTransactionReason::HardReset;
    ASSERT_TRUE(charger->cancel_transaction(request));
    ASSERT_TRUE(transactions_finished.empty());

    PersistentStore reloaded(charger_kvs, "EVSETEST", "boot-3");
    const auto record = reloaded.get_transaction();
    ASSERT_TRUE(record.has_value());
    const ResumeLimits always{parse_resume_situations("Always").value()};
    EXPECT_FALSE(decide_resume(record.value(), "boot-3", always, date::utc_clock::now()).resume);

    charger->cleanup_transactions_on_startup(StopTransactionReason::Reboot);
    EXPECT_EQ(transactions_finished, std::vector<StopTransactionReason>{StopTransactionReason::HardReset});
    EXPECT_EQ(finished_session_ids, std::vector<std::string>{"new-session"});
}

// No energy flowed after the last-alive time, so the transaction ended then
TEST_F(ChargerResumeTest, UnresumedTransactionReportsItsLastAliveTimeAsEndTime) {
    auto transaction = stored();
    transaction.last_alive = "2026-11-24T11:30:00.000Z";
    charger->finish_unresumed_transaction({transaction, StopTransactionReason::PowerLoss});

    ASSERT_EQ(finished_end_times.size(), 1);
    EXPECT_EQ(finished_end_times.front(), "2026-11-24T11:30:00.000Z");
    // only while the signal is handled
    EXPECT_FALSE(charger->get_unresumed_transaction_end_time().has_value());
}

TEST_F(ChargerResumeTest, UnresumedTransactionWithoutLastAliveTimeHasNoEndTime) {
    charger->finish_unresumed_transaction({stored(), StopTransactionReason::PowerLoss});

    ASSERT_EQ(finished_end_times.size(), 1);
    EXPECT_FALSE(finished_end_times.front().has_value());
}

TEST_F(ChargerResumeTest, NoEvAfterResetWithResumptionEndsTheTransactionAsDisconnected) {
    auto transaction = stored();
    transaction.resume_after_reset = true;
    prepare(transaction);
    const auto t0 = std::chrono::steady_clock::now();
    charger->arm_resume_deadline(t0);
    run_resume_deadline(t0 + std::chrono::seconds(11));
    ASSERT_EQ(transactions_finished.size(), 1);
    EXPECT_EQ(transactions_finished.front(), StopTransactionReason::EVDisconnected);
    EXPECT_EQ(finished_session_ids, std::vector<std::string>{"stored-session"});
}

TEST_F(ChargerResumeTest, PrepareResumeAfterResetPausesAndMarksTheRecord) {
    auto& ctx = charger->get_shared_context();
    ctx.session_uuid = "new-session";
    ctx.id_token = token(types::authorization::AuthorizationType::RFID);
    ASSERT_TRUE(charger->start_transaction());
    ctx.flag_transaction_active = true;

    EXPECT_TRUE(charger->prepare_resume_after_reset(true));
    EXPECT_TRUE(ctx.flag_paused_by_evse);
    EXPECT_TRUE(ctx.flag_transaction_active);
    EXPECT_TRUE(transactions_finished.empty());
    EXPECT_TRUE(adapter.meter_stopped.empty());

    PersistentStore reloaded(charger_kvs, "EVSETEST", "boot-3");
    const auto record = reloaded.get_transaction();
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(record->session_uuid, "new-session");
    EXPECT_TRUE(record->resume_after_reset);
}

TEST_F(ChargerResumeTest, PrepareResumeAfterResetWithoutEnergyTransferStoresThePause) {
    auto& ctx = charger->get_shared_context();
    ctx.session_uuid = "new-session";
    ctx.id_token = token(types::authorization::AuthorizationType::RFID);
    ASSERT_TRUE(charger->start_transaction());
    ctx.flag_transaction_active = true;

    EXPECT_TRUE(charger->prepare_resume_after_reset(false));

    PersistentStore reloaded(charger_kvs, "EVSETEST", "boot-3");
    const auto record = reloaded.get_transaction();
    ASSERT_TRUE(record.has_value());
    EXPECT_TRUE(record->energy_transfer_paused);
}

// OCPP 2.1 B13.FR.25: no energy transfer at all in the resumed transaction
TEST_F(ChargerResumeTest, ResumeAfterResetWithoutEnergyTransferStartsPaused) {
    auto transaction = stored();
    transaction.resume_after_reset = true;
    transaction.energy_transfer_paused = true;
    prepare(transaction);
    plug_in();
    EXPECT_TRUE(charger->get_shared_context().flag_transaction_active);
    EXPECT_TRUE(charger->get_shared_context().flag_paused_by_evse);
}

TEST_F(ChargerResumeTest, PauseChargingIsStoredInTheRecord) {
    auto& ctx = charger->get_shared_context();
    ctx.session_uuid = "new-session";
    ctx.id_token = token(types::authorization::AuthorizationType::RFID);
    ASSERT_TRUE(charger->start_transaction());
    ctx.flag_transaction_active = true;

    ASSERT_TRUE(charger->pause_charging());
    {
        PersistentStore reloaded(charger_kvs, "EVSETEST", "boot-3");
        EXPECT_TRUE(reloaded.get_transaction()->paused_externally);
    }

    ASSERT_TRUE(charger->resume_charging());
    PersistentStore reloaded(charger_kvs, "EVSETEST", "boot-3");
    EXPECT_FALSE(reloaded.get_transaction()->paused_externally);
}

// e.g. OCPP 2.1 E17.FR.11
TEST_F(ChargerResumeTest, TransactionPausedByPauseChargingResumesPaused) {
    auto transaction = stored();
    transaction.paused_externally = true;
    prepare(transaction);
    plug_in();
    auto& ctx = charger->get_shared_context();
    EXPECT_TRUE(ctx.flag_transaction_active);
    EXPECT_TRUE(ctx.flag_paused_by_evse);
    EXPECT_TRUE(charger->has_evse_pause_reason(Charger::EvsePauseReason::External));

    ASSERT_TRUE(charger->resume_charging());
    EXPECT_FALSE(ctx.flag_paused_by_evse);
    PersistentStore reloaded(charger_kvs, "EVSETEST", "boot-3");
    EXPECT_FALSE(reloaded.get_transaction()->paused_externally);
}

// A second restart finds the pause as well, whether the EV was detected before it or not
TEST_F(ChargerResumeTest, PauseByPauseChargingSurvivesASecondRestart) {
    const auto stored_pause = [this]() {
        charger_store->flush();
        PersistentStore reloaded(charger_kvs, "EVSETEST", "boot-3");
        return reloaded.get_transaction()->paused_externally;
    };
    auto transaction = stored();
    transaction.paused_externally = true;
    prepare(transaction);
    EXPECT_TRUE(stored_pause());
    plug_in();
    EXPECT_TRUE(stored_pause());
}

TEST_F(ChargerResumeTest, ResumeAfterResetWithEnergyTransferIsNotPaused) {
    auto transaction = stored();
    transaction.resume_after_reset = true;
    prepare(transaction);
    plug_in();
    EXPECT_TRUE(charger->get_shared_context().flag_transaction_active);
    EXPECT_FALSE(charger->get_shared_context().flag_paused_by_evse);
}

TEST_F(ChargerResumeTest, PrepareResumeAfterResetWithoutTransactionHasNothingToKeep) {
    adapter.stored_keys.clear();
    EXPECT_TRUE(charger->prepare_resume_after_reset(true));
    EXPECT_FALSE(charger->get_shared_context().flag_paused_by_evse);
    EXPECT_TRUE(adapter.stored_keys.empty());
}

TEST_F(ChargerResumeTest, PrepareResumeAfterResetFailsWithoutStoredRecord) {
    auto& ctx = charger->get_shared_context();
    ctx.flag_transaction_active = true;
    EXPECT_FALSE(charger->prepare_resume_after_reset(true));
    EXPECT_FALSE(ctx.flag_paused_by_evse);
}

// Consumers end the transaction on TransactionFinished, so the record must be gone by then: after a power cut it would
// be resumed
TEST_F(ChargerResumeTest, TransactionFinishedIsSignalledOnceTheRecordIsCleared) {
    stub::BlockingStoreAdapterStub blocking;
    std::vector<std::unique_ptr<kvsIntf>> blocking_kvs;
    blocking_kvs.push_back(std::make_unique<kvsIntf>(&blocking, Requirement{"store", 0}, "EVSETEST", std::nullopt));
    charger_store = std::make_unique<PersistentStore>(blocking_kvs, "EVSETEST", "boot-2");
    std::optional<json> record_when_finished;
    auto connection = charger->signal_transaction_finished_event.connect(
        [&blocking, &record_when_finished](StopTransactionReason,
                                           std::optional<types::authorization::ProvidedIdToken>) {
            const auto it = blocking.values.find("EVSETEST_session");
            record_when_finished = it == blocking.values.end() ? json(nullptr) : it->second;
        });

    auto& ctx = charger->get_shared_context();
    ctx.session_uuid = "new-session";
    ctx.id_token = token(types::authorization::AuthorizationType::RFID);
    ASSERT_TRUE(charger->start_transaction());
    ctx.flag_transaction_active = true;
    std::thread releaser([&blocking]() {
        blocking.wait_until_entered();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        blocking.release();
    });
    charger->stop_transaction();
    releaser.join();

    connection.disconnect();
    // the charger outlives the blocking kvs
    charger_store =
        std::make_unique<PersistentStore>(charger_kvs, "EVSETEST", "boot-2", PersistentStore::Writes::Immediate);

    ASSERT_TRUE(record_when_finished.has_value());
    EXPECT_EQ(record_when_finished.value(), "");
}

// e.g. stopped by OCPP for the same reset, so OCPPmulti waits for it to end instead
TEST_F(ChargerResumeTest, PrepareResumeAfterResetRefusesATransactionThatIsBeingStopped) {
    auto& ctx = charger->get_shared_context();
    ctx.session_uuid = "new-session";
    ctx.id_token = token(types::authorization::AuthorizationType::RFID);
    ASSERT_TRUE(charger->start_transaction());
    ctx.flag_transaction_active = true;
    types::evse_manager::StopTransactionRequest request;
    request.reason = StopTransactionReason::HardReset;
    ASSERT_TRUE(charger->cancel_transaction(request));

    EXPECT_FALSE(charger->prepare_resume_after_reset(true));

    PersistentStore reloaded(charger_kvs, "EVSETEST", "boot-3");
    const auto record = reloaded.get_transaction();
    ASSERT_TRUE(record.has_value());
    EXPECT_FALSE(record->resume_after_reset);
}

TEST_F(ChargerResumeTest, CancelResumeAfterResetLiftsThePauseAndClearsTheRecord) {
    auto& ctx = charger->get_shared_context();
    ctx.session_uuid = "new-session";
    ctx.id_token = token(types::authorization::AuthorizationType::RFID);
    ASSERT_TRUE(charger->start_transaction());
    ctx.flag_transaction_active = true;
    ASSERT_TRUE(charger->prepare_resume_after_reset(false));

    charger->cancel_resume_after_reset();
    EXPECT_FALSE(ctx.flag_paused_by_evse);
    EXPECT_TRUE(ctx.flag_transaction_active);

    PersistentStore reloaded(charger_kvs, "EVSETEST", "boot-3");
    const auto record = reloaded.get_transaction();
    ASSERT_TRUE(record.has_value());
    EXPECT_FALSE(record->resume_after_reset);
    EXPECT_FALSE(record->energy_transfer_paused);
}

TEST_F(ChargerResumeTest, PrepareResumeAfterResetTwiceKeepsThePauseFromBefore) {
    auto& ctx = charger->get_shared_context();
    ctx.session_uuid = "new-session";
    ctx.id_token = token(types::authorization::AuthorizationType::RFID);
    ASSERT_TRUE(charger->start_transaction());
    ctx.flag_transaction_active = true;
    ASSERT_TRUE(charger->prepare_resume_after_reset(true));
    ASSERT_TRUE(charger->prepare_resume_after_reset(true));

    charger->cancel_resume_after_reset();
    EXPECT_FALSE(ctx.flag_paused_by_evse);
}

// A transaction still waiting for its EV is open for the CSMS and is kept as well
TEST_F(ChargerResumeTest, PrepareResumeAfterResetMarksAPendingResume) {
    prepare(stored());
    EXPECT_TRUE(charger->prepare_resume_after_reset(false));

    PersistentStore reloaded(charger_kvs, "EVSETEST", "boot-3");
    const auto record = reloaded.get_transaction();
    ASSERT_TRUE(record.has_value());
    EXPECT_TRUE(record->resume_after_reset);
    EXPECT_TRUE(record->energy_transfer_paused);
    EXPECT_TRUE(charger->get_internal_context().reset_prepared);

    plug_in();
    EXPECT_TRUE(charger->get_shared_context().flag_paused_by_evse);
}

TEST_F(ChargerResumeTest, CancelResumeAfterResetRestoresAPendingResume) {
    prepare(stored());
    ASSERT_TRUE(charger->prepare_resume_after_reset(false));
    charger->cancel_resume_after_reset();

    PersistentStore reloaded(charger_kvs, "EVSETEST", "boot-3");
    const auto record = reloaded.get_transaction();
    ASSERT_TRUE(record.has_value());
    EXPECT_FALSE(record->resume_after_reset);
    ASSERT_TRUE(charger->get_internal_context().pending_resume.has_value());
    EXPECT_FALSE(charger->get_internal_context().pending_resume->resume_after_reset);
}

// A further restart while waiting for the EV after a reset with resumption must not lose the resumption
TEST_F(ChargerResumeTest, PrepareResumeKeepsTheResetMark) {
    auto transaction = stored();
    transaction.resume_after_reset = true;
    transaction.energy_transfer_paused = true;
    prepare(transaction);

    PersistentStore reloaded(charger_kvs, "EVSETEST", "boot-3");
    const auto record = reloaded.get_transaction();
    ASSERT_TRUE(record.has_value());
    EXPECT_TRUE(record->resume_after_reset);
    EXPECT_TRUE(record->energy_transfer_paused);
    EXPECT_EQ(record->boot_id, "boot-2");
}

TEST_F(ChargerResumeTest, CancelResumeAfterResetKeepsAPauseOfItsOwn) {
    auto& ctx = charger->get_shared_context();
    ctx.flag_transaction_active = true;
    ctx.flag_paused_by_evse = true;
    charger->cancel_resume_after_reset();
    EXPECT_TRUE(ctx.flag_paused_by_evse);
}

TEST_F(ChargerResumeTest, ResumedTransactionReportsTheStartSignedMeterValueOfTheMeter) {
    std::optional<types::units_signed::SignedMeterValue> start_signed_meter_value;
    charger->signal_transaction_finished_event.connect(
        [this, &start_signed_meter_value](StopTransactionReason, std::optional<types::authorization::ProvidedIdToken>) {
            start_signed_meter_value = charger->get_start_signed_meter_value();
        });
    adapter.meter_start_signed_meter_data = "OCMF|start";
    prepare(stored());
    plug_in();

    auto& ctx = charger->get_shared_context();
    ctx.current_state = Charger::EvseState::Finished;
    ctx.flag_ev_plugged_in = false;
    charger->run_state_machine();

    // the interrupted part on resume, the resumed part at the end
    EXPECT_EQ(adapter.meter_stopped, (std::vector<std::string>{"stored-session", "stored-session"}));
    ASSERT_TRUE(start_signed_meter_value.has_value());
    EXPECT_EQ(start_signed_meter_value->signed_meter_data, "OCMF|start");
}

TEST_F(ChargerResumeTest, ResumeReportsTheSignedRecordOfTheInterruptedPart) {
    adapter.meter_signed_meter_data = "closed record";
    adapter.meter_start_signed_meter_data = "start record";
    prepare(stored());
    plug_in();

    ASSERT_EQ(resumed_meter_transactions.size(), 1);
    const auto& interrupted = resumed_meter_transactions.at(0);
    ASSERT_TRUE(interrupted.signed_meter_value.has_value());
    EXPECT_EQ(interrupted.signed_meter_value->signed_meter_data, "closed record");
    ASSERT_TRUE(interrupted.start_signed_meter_value.has_value());
    EXPECT_EQ(interrupted.start_signed_meter_value->signed_meter_data, "start record");
    // the records of the resumed part come with its own stop
    EXPECT_FALSE(charger->get_stop_signed_meter_value().has_value());
}

// OCMF: IS false, IL and IT NONE, no ID
TEST_F(ChargerResumeTest, MeterRecordOfTheResumedPartAssignsNoUser) {
    prepare(stored());
    plug_in();

    ASSERT_EQ(adapter.meter_start_requests.size(), 1);
    const auto& request = adapter.meter_start_requests.at(0);
    EXPECT_EQ(request.at("transaction_id"), "stored-session");
    EXPECT_EQ(request.at("identification_status"), "NOT_ASSIGNED");
    EXPECT_EQ(request.at("identification_type"), "NONE");
    EXPECT_EQ(request.at("identification_level"), "NONE");
    EXPECT_TRUE(request.at("identification_flags").empty());
    EXPECT_FALSE(request.contains("identification_data"));
    EXPECT_FALSE(request.contains("tariff_text"));
}

TEST_F(ChargerResumeTest, MeterRecordOfANewTransactionAssignsTheUser) {
    start_new_transaction();

    ASSERT_EQ(adapter.meter_start_requests.size(), 1);
    const auto& request = adapter.meter_start_requests.at(0);
    EXPECT_EQ(request.at("identification_status"), "ASSIGNED");
    EXPECT_EQ(request.at("identification_type"), "ISO14443");
    EXPECT_EQ(request.at("identification_data"), "STORED_TOKEN");
}

// e.g. the meter closed the record itself on the power loss
TEST_F(ChargerResumeTest, MeterThatCanNotCloseTheInterruptedRecordStillStartsANewOne) {
    adapter.meter_stop_fails = true;
    prepare(stored());
    plug_in();

    ASSERT_EQ(resumed_meter_transactions.size(), 1);
    EXPECT_FALSE(resumed_meter_transactions.at(0).signed_meter_value.has_value());
    EXPECT_EQ(adapter.meter_started, std::vector<std::string>{"stored-session"});
    EXPECT_TRUE(charger->get_shared_context().flag_transaction_active);
}

// No energy that can't be billed
TEST_F(ChargerResumeTest, MeterThatCanNotStartANewRecordEndsTheTransaction) {
    adapter.meter_start_fails = true;
    adapter.meter_signed_meter_data = "closed record";
    charger->get_config_context().fail_on_powermeter_errors = true;
    prepare(stored());
    plug_in();

    EXPECT_TRUE(transactions_resumed.empty());
    const auto& ctx = charger->get_shared_context();
    EXPECT_FALSE(ctx.flag_transaction_active);
    EXPECT_FALSE(ctx.session_active);
    EXPECT_FALSE(charger->get_internal_context().pending_resume.has_value());
    EXPECT_FALSE(charger_store->get_transaction().has_value());
    EXPECT_TRUE(transactions_finished.empty());

    const auto unresumed = charger->take_unresumed_transaction();
    ASSERT_TRUE(unresumed.has_value());
    EXPECT_EQ(unresumed->transaction.session_uuid, "stored-session");
    EXPECT_EQ(unresumed->reason, StopTransactionReason::Other);
    charger->finish_unresumed_transaction(unresumed.value());

    ASSERT_EQ(transactions_finished.size(), 1);
    EXPECT_EQ(finished_session_ids, std::vector<std::string>{"stored-session"});
    // the record closed on the attempt to resume, not stopped a second time
    ASSERT_TRUE(finished_signed_meter_values.at(0).has_value());
    EXPECT_EQ(finished_signed_meter_values.at(0)->signed_meter_data, "closed record");
    EXPECT_EQ(std::count(adapter.meter_stopped.begin(), adapter.meter_stopped.end(), "stored-session"), 1);
}

TEST_F(ChargerResumeTest, EvOfATransactionThatCanNotBeResumedGetsASessionOnceItIsFinished) {
    adapter.meter_start_fails = true;
    charger->get_config_context().fail_on_powermeter_errors = true;
    prepare(stored());
    plug_in();
    EXPECT_EQ(std::find(simple_events.begin(), simple_events.end(), SessionEventEnum::AuthRequired),
              simple_events.end());

    // no authorization and no session while the transaction is not finished
    EXPECT_FALSE(charger->authorize(true, token(types::authorization::AuthorizationType::RFID), {}));
    charger->run_state_machine();
    EXPECT_EQ(sessions_started, 0);

    charger->finish_unresumed_transaction(charger->take_unresumed_transaction().value());
    charger->run_state_machine();
    EXPECT_EQ(sessions_started, 1);
    EXPECT_NE(charger->get_shared_context().session_uuid, "stored-session");
    EXPECT_NE(std::find(simple_events.begin(), simple_events.end(), SessionEventEnum::AuthRequired),
              simple_events.end());
}

TEST_F(ChargerResumeTest, MeterThatCanNotStartANewRecordIsIgnoredIfConfigured) {
    adapter.meter_start_fails = true;
    charger->get_config_context().fail_on_powermeter_errors = false;
    prepare(stored());
    plug_in();

    EXPECT_EQ(transactions_resumed.size(), 1);
    EXPECT_TRUE(charger->get_shared_context().flag_transaction_active);
}

TEST_F(ChargerResumeTest, ResumeReportsThePauseByTheEvse) {
    auto transaction = stored();
    transaction.allow_energy_transfer_resumption = false;
    prepare(transaction);
    plug_in();

    EXPECT_EQ(resumed_paused_by_evse, std::vector<bool>{true});
}

// ---- identification of the EV by its EVCCID (ISO 15118)

namespace {
constexpr auto STORED_EVCC_ID = "AA:BB:CC:DD:EE:FF";
}

struct ChargerResumeIdentificationTest : public ChargerResumeTest {
    void enable_hlc() {
        auto& config = charger->get_config_context();
        config.charge_mode = Charger::ChargeMode::AC;
        config.ac_hlc_enabled = true;
        config.ac_hlc_use_5percent = false;
        config.sleep_before_enabling_pwm_hlc_mode_ms = 0;
    }

    static StoredTransaction stored_with_evcc_id() {
        auto transaction = stored();
        transaction.evcc_id_hash = evcc_id_match_hash(STORED_EVCC_ID);
        return transaction;
    }

    bool event_seen(SessionEventEnum event) const {
        return std::find(simple_events.begin(), simple_events.end(), event) != simple_events.end();
    }

    bool authorize_new_token() {
        types::authorization::ValidationResult validation_result;
        validation_result.authorization_status = types::authorization::AuthorizationStatus::Accepted;
        return charger->authorize(true, token(types::authorization::AuthorizationType::RFID), validation_result);
    }
};

TEST_F(ChargerResumeIdentificationTest, EvWithStoredEvccIdIsIdentifiedBeforeTheTransactionResumes) {
    enable_hlc();
    prepare(stored_with_evcc_id());
    plug_in();

    // no energy and no new session before the EV reported its EVCCID
    EXPECT_TRUE(transactions_resumed.empty());
    const auto& ctx = charger->get_shared_context();
    EXPECT_EQ(ctx.current_state, Charger::EvseState::WaitingForAuthentication);
    EXPECT_FALSE(ctx.session_active);
    EXPECT_FALSE(ctx.flag_authorized);
    EXPECT_FALSE(event_seen(SessionEventEnum::AuthRequired));
    EXPECT_FALSE(authorize_new_token());
    // still waiting later on
    charger->run_state_machine();
    EXPECT_TRUE(transactions_resumed.empty());
    EXPECT_TRUE(charger->get_internal_context().pending_resume.has_value());
}

TEST_F(ChargerResumeIdentificationTest, MatchingEvccIdResumesTheTransaction) {
    enable_hlc();
    prepare(stored_with_evcc_id());
    plug_in();
    // same EVCCID, other notation
    charger->set_evcc_id("aabbccddeeff");
    charger->run_state_machine();

    ASSERT_EQ(transactions_resumed.size(), 1);
    EXPECT_EQ(resumed_paused_by_evse, std::vector<bool>{false});
    EXPECT_EQ(charger->get_session_id(), "stored-session");
    EXPECT_TRUE(event_seen(SessionEventEnum::Authorized));
    EXPECT_FALSE(event_seen(SessionEventEnum::AuthRequired));
    EXPECT_TRUE(charger->get_shared_context().flag_authorized);
}

TEST_F(ChargerResumeIdentificationTest, DifferentEvEndsTheTransactionAndStartsANewSession) {
    enable_hlc();
    prepare(stored_with_evcc_id());
    plug_in();
    charger->set_evcc_id("11:22:33:44:55:66");
    charger->run_state_machine();

    EXPECT_TRUE(transactions_resumed.empty());
    const auto unresumed = charger->take_unresumed_transaction();
    ASSERT_TRUE(unresumed.has_value());
    EXPECT_EQ(unresumed->reason, StopTransactionReason::Other);
    EXPECT_EQ(unresumed->transaction.session_uuid, "stored-session");
    // cleared before the new session can start a transaction
    EXPECT_FALSE(charger_store->get_transaction().has_value());

    // the new session starts only after the transaction is reported finished
    charger->run_state_machine();
    EXPECT_FALSE(charger->get_shared_context().session_active);
    EXPECT_FALSE(event_seen(SessionEventEnum::AuthRequired));
    EXPECT_FALSE(authorize_new_token());

    charger->finish_unresumed_transaction(unresumed.value());
    EXPECT_EQ(transactions_finished, std::vector<StopTransactionReason>{StopTransactionReason::Other});
    EXPECT_EQ(finished_session_ids, std::vector<std::string>{"stored-session"});

    charger->run_state_machine();
    const auto& ctx = charger->get_shared_context();
    EXPECT_TRUE(ctx.session_active);
    EXPECT_NE(charger->get_session_id(), "stored-session");
    EXPECT_TRUE(event_seen(SessionEventEnum::AuthRequired));
    // the new EV needs its own authorization
    EXPECT_FALSE(ctx.flag_authorized);
    EXPECT_EQ(ctx.current_state, Charger::EvseState::WaitingForAuthentication);
    EXPECT_TRUE(authorize_new_token());
}

TEST_F(ChargerResumeIdentificationTest, EvccIdNotReportedInTimeResumesAsUnidentifiedEv) {
    enable_hlc();
    auto& config = charger->get_config_context();
    config.resume_ev_identification_timeout = std::chrono::milliseconds(0);
    config.resume_unidentified_ev = false;
    prepare(stored_with_evcc_id());
    plug_in();
    charger->run_state_machine();

    ASSERT_EQ(transactions_resumed.size(), 1);
    EXPECT_EQ(resumed_paused_by_evse, std::vector<bool>{true});
    EXPECT_TRUE(charger->get_shared_context().flag_paused_by_evse);
}

// DC delivers no energy before the ISO 15118 session, which starts with the EVCCID
TEST_F(ChargerResumeIdentificationTest, DcWaitsForTheEvccIdWithoutTimeout) {
    auto& config = charger->get_config_context();
    config.charge_mode = Charger::ChargeMode::DC;
    config.sleep_before_enabling_pwm_hlc_mode_ms = 0;
    config.resume_ev_identification_timeout = std::chrono::milliseconds(0);
    prepare(stored_with_evcc_id());
    plug_in();
    charger->run_state_machine();

    EXPECT_TRUE(transactions_resumed.empty());
    EXPECT_TRUE(charger->get_internal_context().pending_resume.has_value());
    EXPECT_FALSE(charger->get_shared_context().flag_authorized);

    charger->set_evcc_id(STORED_EVCC_ID);
    charger->run_state_machine();

    ASSERT_EQ(transactions_resumed.size(), 1);
    EXPECT_EQ(resumed_paused_by_evse, std::vector<bool>{false});
}

TEST_F(ChargerResumeIdentificationTest, DcEndsTheTransactionForADifferentEvAfterTheTimeout) {
    auto& config = charger->get_config_context();
    config.charge_mode = Charger::ChargeMode::DC;
    config.sleep_before_enabling_pwm_hlc_mode_ms = 0;
    config.resume_ev_identification_timeout = std::chrono::milliseconds(0);
    prepare(stored_with_evcc_id());
    plug_in();
    charger->run_state_machine();

    charger->set_evcc_id("11:22:33:44:55:66");
    charger->run_state_machine();

    EXPECT_TRUE(transactions_resumed.empty());
    EXPECT_FALSE(charger->get_internal_context().pending_resume.has_value());
    EXPECT_FALSE(charger->get_shared_context().flag_authorized);
}

TEST_F(ChargerResumeIdentificationTest, AcResumesWithoutWaitingIfIdentificationIsDisabled) {
    enable_hlc();
    charger->get_config_context().resume_identify_ev = false;
    prepare(stored_with_evcc_id());
    plug_in();
    charger->run_state_machine();

    ASSERT_EQ(transactions_resumed.size(), 1);
    EXPECT_EQ(resumed_paused_by_evse, std::vector<bool>{false});

    charger->set_evcc_id("11:22:33:44:55:66");
    charger->run_state_machine();

    EXPECT_EQ(transactions_resumed.size(), 1);
    EXPECT_TRUE(transactions_finished.empty());
    EXPECT_TRUE(charger->get_shared_context().flag_transaction_active);
}

TEST_F(ChargerResumeIdentificationTest, DcResumesForADifferentEvIfIdentificationIsDisabled) {
    auto& config = charger->get_config_context();
    config.charge_mode = Charger::ChargeMode::DC;
    config.sleep_before_enabling_pwm_hlc_mode_ms = 0;
    config.resume_identify_ev = false;
    prepare(stored_with_evcc_id());
    plug_in();
    charger->run_state_machine();

    ASSERT_EQ(transactions_resumed.size(), 1);
    EXPECT_EQ(resumed_paused_by_evse, std::vector<bool>{false});

    charger->set_evcc_id("11:22:33:44:55:66");
    charger->run_state_machine();

    EXPECT_EQ(transactions_resumed.size(), 1);
    EXPECT_TRUE(transactions_finished.empty());
    EXPECT_TRUE(charger->get_shared_context().flag_transaction_active);
}

TEST_F(ChargerResumeIdentificationTest, DisabledIdentificationResumesPausedUnlessUnidentifiedEvsMayContinue) {
    enable_hlc();
    auto& config = charger->get_config_context();
    config.resume_identify_ev = false;
    config.resume_unidentified_ev = false;
    prepare(stored_with_evcc_id());
    plug_in();
    charger->run_state_machine();

    ASSERT_EQ(transactions_resumed.size(), 1);
    EXPECT_EQ(resumed_paused_by_evse, std::vector<bool>{true});
}

// The stored EVCCID identifies the EV that started the transaction, also at the next restart
TEST_F(ChargerResumeIdentificationTest, EvccIdReportedAfterTheTimeoutDoesNotReplaceTheStoredOne) {
    enable_hlc();
    charger->get_config_context().resume_ev_identification_timeout = std::chrono::milliseconds(0);
    prepare(stored_with_evcc_id());
    plug_in();
    charger->run_state_machine();
    ASSERT_EQ(transactions_resumed.size(), 1);

    charger->set_evcc_id("11:22:33:44:55:66");

    EXPECT_EQ(charger_store->get_transaction()->evcc_id_hash, evcc_id_match_hash(STORED_EVCC_ID));
}

TEST_F(ChargerResumeIdentificationTest, UnidentifiedEvContinuesByDefault) {
    enable_hlc();
    charger->get_config_context().resume_ev_identification_timeout = std::chrono::milliseconds(0);
    prepare(stored_with_evcc_id());
    plug_in();
    charger->run_state_machine();

    ASSERT_EQ(transactions_resumed.size(), 1);
    EXPECT_EQ(resumed_paused_by_evse, std::vector<bool>{false});
}

TEST_F(ChargerResumeIdentificationTest, BasicChargingResumesPausedIfConfiguredForUnidentifiedEvs) {
    charger->get_config_context().resume_unidentified_ev = false;
    prepare(stored());
    plug_in();

    ASSERT_EQ(transactions_resumed.size(), 1);
    EXPECT_EQ(resumed_paused_by_evse, std::vector<bool>{true});
}

TEST_F(ChargerResumeIdentificationTest, StoredEvccIdWithoutHlcCanNotIdentifyTheEv) {
    charger->get_config_context().resume_unidentified_ev = false;
    prepare(stored_with_evcc_id());
    plug_in();

    // no wait for an EVCCID that can't come
    ASSERT_EQ(transactions_resumed.size(), 1);
    EXPECT_EQ(resumed_paused_by_evse, std::vector<bool>{true});
}

TEST_F(ChargerResumeIdentificationTest, UnidentifiedEvGetsNoRandomDelayWhenPaused) {
    bool drawn{false};
    charger->draw_random_delay = [&drawn](std::chrono::seconds range) {
        drawn = true;
        return range;
    };
    charger->get_config_context().resume_unidentified_ev = false;
    auto transaction = stored_with_evcc_id();
    transaction.random_delay_range = std::chrono::seconds(60);
    prepare(transaction);
    plug_in();

    EXPECT_FALSE(drawn);
    EXPECT_EQ(resumed_paused_by_evse, std::vector<bool>{true});
    EXPECT_TRUE(charger->has_evse_pause_reason(Charger::EvsePauseReason::EvNotIdentified));
}

TEST_F(ChargerResumeIdentificationTest, EvccIdIsStoredWithTheTransaction) {
    charger->set_evcc_id(STORED_EVCC_ID);
    start_new_transaction();

    const auto record = charger_store->get_transaction();
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(record->evcc_id_hash, evcc_id_match_hash(STORED_EVCC_ID));
    EXPECT_EQ(adapter.values.at("EVSETEST_session").dump().find("AA:BB"), std::string::npos);
}

TEST_F(ChargerResumeIdentificationTest, EvccIdReportedAfterTheTransactionStartIsStored) {
    start_new_transaction();
    EXPECT_FALSE(charger_store->get_transaction()->evcc_id_hash.has_value());

    charger->set_evcc_id(STORED_EVCC_ID);
    EXPECT_EQ(charger_store->get_transaction()->evcc_id_hash, evcc_id_match_hash(STORED_EVCC_ID));
}

TEST_F(ChargerResumeIdentificationTest, EvccIdOfAnEarlierPlugInDoesNotIdentifyTheEv) {
    enable_hlc();
    charger->set_evcc_id(STORED_EVCC_ID);
    prepare(stored_with_evcc_id());
    // the Idle state before the next plug-in forgets the EVCCID
    auto& ctx = charger->get_shared_context();
    ctx.current_state = Charger::EvseState::Finished;
    charger->run_state_machine();
    ctx.current_state = Charger::EvseState::Idle;
    charger->run_state_machine();
    plug_in();

    EXPECT_TRUE(transactions_resumed.empty());
    EXPECT_TRUE(charger->get_internal_context().pending_resume.has_value());
}

TEST_F(ChargerResumeTest, NoEvBeforeTheDeadlineReportsTheStartSignedMeterValueOfTheMeter) {
    std::optional<types::units_signed::SignedMeterValue> start_signed_meter_value;
    charger->signal_transaction_finished_event.connect(
        [this, &start_signed_meter_value](StopTransactionReason, std::optional<types::authorization::ProvidedIdToken>) {
            start_signed_meter_value = charger->get_start_signed_meter_value();
        });
    adapter.meter_start_signed_meter_data = "OCMF|start";
    prepare(stored());
    const auto t0 = std::chrono::steady_clock::now();
    charger->arm_resume_deadline(t0);
    run_resume_deadline(t0 + std::chrono::seconds(11));
    ASSERT_TRUE(start_signed_meter_value.has_value());
    EXPECT_EQ(start_signed_meter_value->signed_meter_data, "OCMF|start");
}

TEST_F(ChargerResumeTest, DeadlineWithoutPendingResumeDoesNothing) {
    const auto t0 = std::chrono::steady_clock::now();
    charger->arm_resume_deadline(t0);
    run_resume_deadline(t0 + std::chrono::hours(1));
    EXPECT_TRUE(transactions_finished.empty());
    EXPECT_TRUE(adapter.meter_stopped.empty());
}

TEST_F(ChargerResumeTest, DeadlineStartsOnlyWhenArmed) {
    prepare(stored());
    run_resume_deadline(std::chrono::steady_clock::now() + std::chrono::hours(1));
    EXPECT_TRUE(transactions_finished.empty());
}

TEST_F(ChargerResumeTest, AuthorizationWhileResumePendingIsIgnored) {
    prepare(stored());
    types::authorization::ValidationResult validation_result;
    validation_result.authorization_status = types::authorization::AuthorizationStatus::Accepted;
    EXPECT_FALSE(charger->authorize(true, token(types::authorization::AuthorizationType::RFID), validation_result));
    EXPECT_FALSE(charger->get_shared_context().session_active);
    EXPECT_EQ(sessions_started, 0);
}

TEST_F(ChargerResumeTest, StartTransactionStoresAResumableRecord) {
    auto& ctx = charger->get_shared_context();
    ctx.session_uuid = "new-session";
    ctx.id_token = token(types::authorization::AuthorizationType::PlugAndCharge);
    ctx.authorized_pnc = true;

    ASSERT_TRUE(charger->start_transaction());

    PersistentStore reloaded(charger_kvs, "EVSETEST", "boot-3");
    const auto record = reloaded.get_transaction();
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(record->session_uuid, "new-session");
    ASSERT_TRUE(record->id_token.has_value());
    EXPECT_EQ(record->id_token->hash, everest::helpers::id_token_match_hash("STORED_TOKEN"));
    EXPECT_EQ(record->id_token->authorization_type, types::authorization::AuthorizationType::PlugAndCharge);
    EXPECT_EQ(record->boot_id, "boot-2");
    EXPECT_FALSE(record->clean_shutdown);
    EXPECT_TRUE(record->last_alive.has_value());
    EXPECT_TRUE(record->transaction_started_at.has_value());
}

TEST_F(ChargerResumeTest, LastAliveIsRefreshedEveryInterval) {
    charger->get_config_context().resume_transaction_alive_interval = std::chrono::seconds(30);
    auto& ctx = charger->get_shared_context();
    ctx.session_uuid = "new-session";
    ctx.id_token = token(types::authorization::AuthorizationType::RFID);
    ASSERT_TRUE(charger->start_transaction());

    const auto t0 = std::chrono::steady_clock::now();
    adapter.stored_keys.clear();
    EXPECT_FALSE(charger->update_last_alive(t0));
    EXPECT_FALSE(charger->update_last_alive(t0 + std::chrono::seconds(29)));
    EXPECT_TRUE(charger->update_last_alive(t0 + std::chrono::seconds(30)));
    EXPECT_FALSE(charger->update_last_alive(t0 + std::chrono::seconds(31)));
    EXPECT_TRUE(charger->update_last_alive(t0 + std::chrono::seconds(60)));
    // the main loop writes after releasing the state machine lock
    EXPECT_TRUE(adapter.stored_keys.empty());
}

TEST_F(ChargerResumeTest, LastAliveIsNotWrittenWithoutTransaction) {
    charger->get_config_context().resume_transaction_alive_interval = std::chrono::seconds(30);
    const auto t0 = std::chrono::steady_clock::now();
    EXPECT_FALSE(charger->update_last_alive(t0));
    EXPECT_FALSE(charger->update_last_alive(t0 + std::chrono::minutes(5)));
}

TEST_F(ChargerResumeTest, LastAliveDisabledWithZeroInterval) {
    charger->get_config_context().resume_transaction_alive_interval = std::chrono::seconds(0);
    auto& ctx = charger->get_shared_context();
    ctx.session_uuid = "new-session";
    ctx.id_token = token(types::authorization::AuthorizationType::RFID);
    ASSERT_TRUE(charger->start_transaction());
    adapter.stored_keys.clear();

    const auto t0 = std::chrono::steady_clock::now();
    EXPECT_FALSE(charger->update_last_alive(t0));
    EXPECT_FALSE(charger->update_last_alive(t0 + std::chrono::minutes(5)));
}

// The kvs and power meter commands that end the transaction must not run under the state machine lock
TEST_F(ChargerResumeTest, ExpiredDeadlineLeavesTheMeterToTheCallerOutsideTheLock) {
    prepare(stored());
    const auto t0 = std::chrono::steady_clock::now();
    charger->arm_resume_deadline(t0);
    const auto expired = charger->check_resume_deadline(t0 + std::chrono::seconds(11));
    ASSERT_TRUE(expired.has_value());
    EXPECT_EQ(expired->transaction.session_uuid, "stored-session");
    EXPECT_EQ(expired->reason, StopTransactionReason::PowerLoss);
    EXPECT_TRUE(adapter.meter_stopped.empty());
    EXPECT_TRUE(transactions_finished.empty());
    EXPECT_FALSE(charger->get_internal_context().pending_resume.has_value());
    // the record is gone before a new session of a plug-in in between can store its own
    EXPECT_FALSE(charger_store->get_transaction().has_value());
    EXPECT_FALSE(charger->check_resume_deadline(t0 + std::chrono::seconds(12)).has_value());
}

TEST_F(ChargerResumeTest, FinishingAnUnresumedTransactionDoesNotHoldTheLockDuringMeterCommands) {
    stub::BlockingStoreAdapterStub blocking;
    std::vector<std::unique_ptr<powermeterIntf>> blocking_meter;
    blocking_meter.push_back(
        std::make_unique<powermeterIntf>(&blocking, Requirement{"powermeter_car_side", 0}, "EVSETEST", std::nullopt));
    charger_powermeter_billing.swap(blocking_meter);
    blocking.block_meter = true;

    prepare(stored());
    const auto t0 = std::chrono::steady_clock::now();
    charger->arm_resume_deadline(t0);
    const auto expired = charger->check_resume_deadline(t0 + std::chrono::seconds(11));
    ASSERT_TRUE(expired.has_value());

    std::thread finisher([this, &expired]() { charger->finish_unresumed_transaction(expired.value()); });
    blocking.wait_until_entered();
    auto locked_call = std::async(std::launch::async, [this]() { return charger->get_authorized_eim(); });
    EXPECT_EQ(locked_call.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    blocking.release();
    finisher.join();
    charger_powermeter_billing.swap(blocking_meter);

    ASSERT_EQ(transactions_finished.size(), 1);
    EXPECT_EQ(finished_session_ids, std::vector<std::string>{"stored-session"});
}

// A session started by a plug-in after the deadline keeps its own ID and meter data
TEST_F(ChargerResumeTest, FinishingAnUnresumedTransactionLeavesANewSessionAlone) {
    prepare(stored());
    const auto t0 = std::chrono::steady_clock::now();
    charger->arm_resume_deadline(t0);
    const auto expired = charger->check_resume_deadline(t0 + std::chrono::seconds(11));
    ASSERT_TRUE(expired.has_value());
    auto& ctx = charger->get_shared_context();
    ctx.session_uuid = "new-session";
    ctx.start_signed_meter_value.reset();

    charger->finish_unresumed_transaction(expired.value());
    EXPECT_EQ(finished_session_ids, std::vector<std::string>{"stored-session"});
    EXPECT_EQ(ctx.session_uuid, "new-session");
    EXPECT_FALSE(ctx.start_signed_meter_value.has_value());
}

TEST_F(ChargerResumeTest, CancelResumeAfterResetKeepsAPauseRequestedMeanwhile) {
    start_new_transaction();
    ASSERT_TRUE(charger->prepare_resume_after_reset(true));
    EXPECT_TRUE(charger->pause_charging());
    charger->cancel_resume_after_reset();
    EXPECT_TRUE(charger->get_shared_context().flag_paused_by_evse);
}

TEST_F(ChargerResumeTest, ResumeRequestedDuringResetPreparationTakesEffectOnCancel) {
    start_new_transaction();
    auto& ctx = charger->get_shared_context();
    ASSERT_TRUE(charger->pause_charging());
    ASSERT_TRUE(charger->prepare_resume_after_reset(true));
    EXPECT_TRUE(charger->resume_charging());
    // no energy until the reset is called off
    EXPECT_TRUE(ctx.flag_paused_by_evse);
    charger->cancel_resume_after_reset();
    EXPECT_FALSE(ctx.flag_paused_by_evse);
}

// OCPP 2.1 E17.FR.12: a power loss is not a reset, the policy stored with the transaction decides
TEST_F(ChargerResumeTest, ResumeWithoutEnergyTransferResumptionStartsPaused) {
    auto transaction = stored();
    transaction.allow_energy_transfer_resumption = false;
    prepare(transaction);
    plug_in();
    EXPECT_TRUE(charger->get_shared_context().flag_transaction_active);
    EXPECT_TRUE(charger->get_shared_context().flag_paused_by_evse);
}

TEST_F(ChargerResumeTest, ResumptionPolicySetWhileWaitingForTheEvApplies) {
    prepare(stored());
    charger->set_transaction_resumption_policy(ResumptionPolicy{false, std::chrono::seconds(0)});
    plug_in();
    EXPECT_TRUE(charger->get_shared_context().flag_paused_by_evse);

    PersistentStore reloaded(charger_kvs, "EVSETEST", "boot-3");
    const auto record = reloaded.get_transaction();
    ASSERT_TRUE(record.has_value());
    EXPECT_FALSE(record->allow_energy_transfer_resumption);
}

// OCPPmulti may set the policy before EvseManager has decided to resume
TEST_F(ChargerResumeTest, ResumptionPolicySetBeforeTheResumeIsPreparedApplies) {
    charger->set_transaction_resumption_policy(ResumptionPolicy{false, std::chrono::seconds(0)});
    prepare(stored());
    plug_in();
    EXPECT_TRUE(charger->get_shared_context().flag_transaction_active);
    EXPECT_TRUE(charger->get_shared_context().flag_paused_by_evse);
}

TEST_F(ChargerResumeTest, StartTransactionStoresTheResumptionPolicy) {
    charger->set_transaction_resumption_policy(ResumptionPolicy{false, std::chrono::seconds(60)});
    start_new_transaction();

    PersistentStore reloaded(charger_kvs, "EVSETEST", "boot-3");
    const auto record = reloaded.get_transaction();
    ASSERT_TRUE(record.has_value());
    EXPECT_FALSE(record->allow_energy_transfer_resumption);
    EXPECT_EQ(record->max_outage, std::chrono::seconds(60));
}

// The reset mark applies to one restart only: a later power loss is judged by the usual rules
// ---- pause reasons and random delay of a resumed transaction (e.g. OCPP 2.1 E17.FR.18)

TEST_F(ChargerResumeTest, RandomDelayPausesByEvseUntilItEnds) {
    std::optional<std::chrono::seconds> drawn_from;
    charger->draw_random_delay = [&drawn_from](std::chrono::seconds range) {
        drawn_from = range;
        return std::chrono::seconds(30);
    };
    auto transaction = stored();
    transaction.random_delay_range = std::chrono::seconds(60);
    prepare(transaction);
    plug_in();

    EXPECT_EQ(drawn_from, std::chrono::seconds(60));
    EXPECT_EQ(resumed_paused_by_evse, std::vector<bool>{true});
    EXPECT_TRUE(charger->has_evse_pause_reason(Charger::EvsePauseReason::RandomDelay));
    run_until(Charger::EvseState::ChargingPausedEVSE);
    // no energy at all before the delay ends
    EXPECT_EQ(charger->get_shared_context().current_state, Charger::EvseState::ChargingPausedEVSE);
    EXPECT_TRUE(charger->get_shared_context().flag_paused_by_evse);
}

TEST_F(ChargerResumeTest, EndOfTheRandomDelayLiftsThePause) {
    resume_with_random_delay(std::chrono::seconds(30));
    run_until(Charger::EvseState::ChargingPausedEVSE);
    ASSERT_EQ(charger->get_shared_context().current_state, Charger::EvseState::ChargingPausedEVSE);

    charger->get_internal_context().resumed_session_pause_ends =
        std::chrono::steady_clock::now() - std::chrono::seconds(1);
    charger->run_state_machine();

    EXPECT_FALSE(charger->get_shared_context().flag_paused_by_evse);
    EXPECT_FALSE(charger->get_internal_context().resumed_session_pause_ends.has_value());
}

TEST_F(ChargerResumeTest, RandomDelayThatIsNotOverKeepsThePause) {
    resume_with_random_delay(std::chrono::seconds(30));
    run_until(Charger::EvseState::ChargingPausedEVSE);
    charger->run_state_machine();

    EXPECT_TRUE(charger->has_evse_pause_reason(Charger::EvsePauseReason::RandomDelay));
}

TEST_F(ChargerResumeTest, RandomDelayOfZeroDoesNotPause) {
    resume_with_random_delay(std::chrono::seconds(0));

    EXPECT_EQ(resumed_paused_by_evse, std::vector<bool>{false});
    EXPECT_FALSE(charger->get_shared_context().flag_paused_by_evse);
    EXPECT_FALSE(charger->get_internal_context().resumed_session_pause_ends.has_value());
}

TEST_F(ChargerResumeTest, NoRandomDelayWithoutEnergyTransfer) {
    bool drawn{false};
    charger->draw_random_delay = [&drawn](std::chrono::seconds range) {
        drawn = true;
        return range;
    };
    auto transaction = stored();
    transaction.random_delay_range = std::chrono::seconds(60);
    transaction.allow_energy_transfer_resumption = false;
    prepare(transaction);
    plug_in();

    EXPECT_FALSE(drawn);
    EXPECT_TRUE(charger->has_evse_pause_reason(Charger::EvsePauseReason::EnergyTransferNotAllowed));
    EXPECT_FALSE(charger->has_evse_pause_reason(Charger::EvsePauseReason::RandomDelay));
}

// e.g. a pause policy pauses the transaction while the random delay runs
TEST_F(ChargerResumeTest, PauseRequestedDuringTheRandomDelayStaysWhenItEnds) {
    resume_with_random_delay(std::chrono::seconds(30));
    ASSERT_TRUE(charger->pause_charging());
    run_until(Charger::EvseState::ChargingPausedEVSE);

    charger->get_internal_context().resumed_session_pause_ends =
        std::chrono::steady_clock::now() - std::chrono::seconds(1);
    charger->run_state_machine();

    EXPECT_TRUE(charger->get_shared_context().flag_paused_by_evse);
    EXPECT_TRUE(charger->has_evse_pause_reason(Charger::EvsePauseReason::External));
    EXPECT_FALSE(charger->has_evse_pause_reason(Charger::EvsePauseReason::RandomDelay));
}

// The random delay spreads the restart of many stations (E17.FR.18); a resume request does not skip it
TEST_F(ChargerResumeTest, ResumeRequestedDuringTheRandomDelayDoesNotEndIt) {
    resume_with_random_delay(std::chrono::seconds(30));

    EXPECT_TRUE(charger->resume_charging());

    EXPECT_TRUE(charger->get_shared_context().flag_paused_by_evse);
    EXPECT_TRUE(charger->has_evse_pause_reason(Charger::EvsePauseReason::RandomDelay));
}

// The random delay is for an unexpected restart, not for a reset
TEST_F(ChargerResumeTest, ResumeAfterResetHasNoRandomDelay) {
    bool drawn{false};
    charger->draw_random_delay = [&drawn](std::chrono::seconds range) {
        drawn = true;
        return range;
    };
    auto transaction = stored();
    transaction.random_delay_range = std::chrono::seconds(60);
    transaction.resume_after_reset = true;
    prepare(transaction);
    plug_in();

    EXPECT_FALSE(drawn);
    EXPECT_FALSE(charger->get_shared_context().flag_paused_by_evse);
}

TEST_F(ChargerResumeTest, ResumeRequestLiftsThePauseWithoutEnergyTransfer) {
    auto transaction = stored();
    transaction.allow_energy_transfer_resumption = false;
    prepare(transaction);
    plug_in();
    ASSERT_TRUE(charger->has_evse_pause_reason(Charger::EvsePauseReason::EnergyTransferNotAllowed));

    EXPECT_TRUE(charger->resume_charging());

    EXPECT_FALSE(charger->get_shared_context().flag_paused_by_evse);
}

TEST_F(ChargerResumeTest, StopOfTheSessionClearsAllPauseReasons) {
    resume_with_random_delay(std::chrono::seconds(30));
    ASSERT_TRUE(charger->pause_charging());
    ASSERT_TRUE(charger->prepare_resume_after_reset(true));

    auto& ctx = charger->get_shared_context();
    ctx.flag_ev_plugged_in = false;
    ctx.current_state = Charger::EvseState::Finished;
    charger->run_state_machine();

    EXPECT_FALSE(ctx.flag_paused_by_evse);
    EXPECT_TRUE(ctx.evse_pause_reasons.none());
    EXPECT_FALSE(charger->get_internal_context().reset_prepared);
    EXPECT_FALSE(charger->get_internal_context().resumed_session_pause_ends.has_value());
}

TEST_F(ChargerResumeTest, ResumptionPolicyCanForbidTheResumptionOfTheStoredTransaction) {
    start_new_transaction();
    ResumptionPolicy policy;
    policy.allow_resumption = false;
    policy.random_delay_range = std::chrono::seconds(30);
    charger->set_transaction_resumption_policy(policy);

    const auto record = charger_store->get_transaction();
    ASSERT_TRUE(record.has_value());
    EXPECT_FALSE(record->allow_resumption);
    EXPECT_EQ(record->random_delay_range, std::chrono::seconds(30));
}

TEST_F(ChargerResumeTest, ResumeAfterResetClearsTheResetMark) {
    auto transaction = stored();
    transaction.resume_after_reset = true;
    transaction.energy_transfer_paused = true;
    prepare(transaction);
    plug_in();

    PersistentStore reloaded(charger_kvs, "EVSETEST", "boot-3");
    const auto record = reloaded.get_transaction();
    ASSERT_TRUE(record.has_value());
    EXPECT_FALSE(record->resume_after_reset);
    EXPECT_FALSE(record->energy_transfer_paused);
}

// A reset prepared while the transaction waited for its EV is still coming
TEST_F(ChargerResumeTest, ResumeWhileAResetIsPreparedKeepsTheResetMark) {
    prepare(stored());
    ASSERT_TRUE(charger->prepare_resume_after_reset(false));
    plug_in();

    EXPECT_TRUE(charger->get_shared_context().flag_paused_by_evse);
    PersistentStore reloaded(charger_kvs, "EVSETEST", "boot-3");
    const auto record = reloaded.get_transaction();
    ASSERT_TRUE(record.has_value());
    EXPECT_TRUE(record->resume_after_reset);
    EXPECT_TRUE(record->energy_transfer_paused);
}

TEST_F(ChargerResumeTest, CancelledResetKeepsThePauseOfATransactionResumedMeanwhile) {
    auto transaction = stored();
    transaction.allow_energy_transfer_resumption = false;
    prepare(transaction);
    ASSERT_TRUE(charger->prepare_resume_after_reset(true));
    plug_in();
    ASSERT_TRUE(charger->get_shared_context().flag_paused_by_evse);

    charger->cancel_resume_after_reset();
    EXPECT_TRUE(charger->get_shared_context().flag_paused_by_evse);
    PersistentStore reloaded(charger_kvs, "EVSETEST", "boot-3");
    const auto record = reloaded.get_transaction();
    ASSERT_TRUE(record.has_value());
    EXPECT_FALSE(record->resume_after_reset);
}

TEST_F(ChargerResumeTest, CancelledResetKeepsAPolicyChangeOfTheWaitingTransaction) {
    prepare(stored());
    ASSERT_TRUE(charger->prepare_resume_after_reset(true));
    charger->set_transaction_resumption_policy(ResumptionPolicy{false, std::chrono::seconds(0)});
    charger->cancel_resume_after_reset();

    plug_in();
    EXPECT_TRUE(charger->get_shared_context().flag_paused_by_evse);
}

// The mark of an earlier reset survives a reset that did not take place
TEST_F(ChargerResumeTest, CancelledResetRestoresTheMarkOfAnEarlierReset) {
    auto transaction = stored();
    transaction.resume_after_reset = true;
    transaction.energy_transfer_paused = true;
    prepare(transaction);
    ASSERT_TRUE(charger->prepare_resume_after_reset(true));
    charger->cancel_resume_after_reset();

    PersistentStore reloaded(charger_kvs, "EVSETEST", "boot-3");
    const auto record = reloaded.get_transaction();
    ASSERT_TRUE(record.has_value());
    EXPECT_TRUE(record->resume_after_reset);
    EXPECT_TRUE(record->energy_transfer_paused);
}

} // namespace
