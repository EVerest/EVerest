// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <component_state_manager_mock.hpp>
#include <device_model_test_helper.hpp>
#include <test_temp_paths.hpp>

#include <everest/timer/timer.hpp>
#include <ocpp/v2/evse.hpp>

namespace ocpp::v2 {

using namespace std::chrono_literals;

class EvsePricingTriggerTest : public ::testing::Test {
protected:
    static constexpr auto WAIT_TIMEOUT = 10s;

    void SetUp() override {
        database_handler->open_connection();
        evse = std::make_unique<Evse>(
            1, 1, *device_model_test_helper.get_device_model(), database_handler,
            std::make_shared<::testing::NiceMock<ComponentStateManagerMock>>(),
            [](const MeterValue&, EnhancedTransaction&) {}, [](std::int32_t) {}, &thread);

        SampledValue energy;
        energy.value = 1000.0F;
        energy.measurand = MeasurandEnum::Energy_Active_Import_Register;
        MeterValue meter_value;
        meter_value.sampledValue.push_back(energy);
        evse->on_meter_value(meter_value);
    }

    void trigger_after(const std::chrono::milliseconds delay,
                       std::function<void(const std::vector<MeterValue>&)> send) {
        evse->set_meter_value_pricing_triggers(std::nullopt, std::nullopt, DateTime(date::utc_clock::now() + delay),
                                               std::move(send), thread);
    }

    DeviceModelTestHelper device_model_test_helper;
    std::shared_ptr<DatabaseHandler> database_handler{std::make_shared<DatabaseHandler>(
        std::make_unique<everest::db::sqlite::Connection>(libocpp_test::unique_temp_path("ocpp2_evse", ".db")),
        MIGRATION_FILES_LOCATION_V2)};
    everest::lib::timer::TimerThread thread;
    std::unique_ptr<Evse> evse;
};

TEST_F(EvsePricingTriggerTest, sends_the_meter_value_at_the_trigger_time) {
    std::promise<std::size_t> sent;

    trigger_after(50ms, [&sent](const std::vector<MeterValue>& meter_values) { sent.set_value(meter_values.size()); });

    auto future = sent.get_future();
    ASSERT_EQ(future.wait_for(WAIT_TIMEOUT), std::future_status::ready);
    EXPECT_EQ(future.get(), 1);
}

TEST_F(EvsePricingTriggerTest, a_trigger_that_is_replaced_while_it_sends_finishes_before) {
    std::promise<void> sending;
    std::atomic<bool> sent{false};
    trigger_after(50ms, [&](const std::vector<MeterValue>&) {
        sending.set_value();
        std::this_thread::sleep_for(300ms);
        sent = true;
    });
    ASSERT_EQ(sending.get_future().wait_for(WAIT_TIMEOUT), std::future_status::ready);

    trigger_after(1h, [](const std::vector<MeterValue>&) {});

    EXPECT_TRUE(sent);
}

TEST_F(EvsePricingTriggerTest, the_destructor_waits_for_a_trigger_that_sends) {
    std::promise<void> sending;
    std::atomic<bool> sent{false};
    trigger_after(50ms, [&](const std::vector<MeterValue>&) {
        sending.set_value();
        std::this_thread::sleep_for(300ms);
        sent = true;
    });
    ASSERT_EQ(sending.get_future().wait_for(WAIT_TIMEOUT), std::future_status::ready);

    evse.reset();

    EXPECT_TRUE(sent);
}

} // namespace ocpp::v2
