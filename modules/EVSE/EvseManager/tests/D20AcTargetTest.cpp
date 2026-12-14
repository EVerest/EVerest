// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gtest/gtest.h>

#include <chrono>
#include <future>
#include <thread>
#include <vector>

#include "d20_ac_target.hpp"

namespace {

using module::D20AcTarget;
using types::iso15118::ServiceCategory;

TEST(D20AcTargetTest, ac_selection_sends_the_last_max_current_at_once) {
    for (const auto service :
         {ServiceCategory::AC, ServiceCategory::AC_BPT, ServiceCategory::AC_DER_IEC, ServiceCategory::AC_DER_SAE}) {
        std::vector<float> sent;
        D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

        target.update(16.0f);
        target.update(10.0f);
        EXPECT_TRUE(sent.empty());

        target.select(service);
        EXPECT_EQ(sent, std::vector<float>{10.0f}) << service_category_to_string(service);
    }
}

TEST(D20AcTargetTest, ac_selection_without_a_max_current_sends_the_next_one) {
    std::vector<float> sent;
    D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

    target.select(ServiceCategory::AC);
    EXPECT_TRUE(sent.empty());

    target.update(5.0f);
    EXPECT_EQ(sent, std::vector<float>{5.0f});
}

TEST(D20AcTargetTest, clear_stops_sending) {
    std::vector<float> sent;
    D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

    target.select(ServiceCategory::AC);
    target.update(5.0f);
    target.clear();
    target.update(6.0f);
    EXPECT_EQ(sent, std::vector<float>{5.0f});
}

TEST(D20AcTargetTest, dc_selection_sends_nothing) {
    std::vector<float> sent;
    D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

    target.update(16.0f);
    target.select(ServiceCategory::DC);
    target.update(20.0f);
    EXPECT_TRUE(sent.empty());

    target.select(ServiceCategory::AC);
    EXPECT_EQ(sent, std::vector<float>{20.0f});
}

TEST(D20AcTargetTest, export_current_is_not_replayed_to_a_service_without_export) {
    std::vector<float> sent;
    D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

    target.update(-10.0f);
    target.select(ServiceCategory::AC);
    EXPECT_TRUE(sent.empty());

    target.update(-8.0f);
    EXPECT_TRUE(sent.empty());

    target.update(6.0f);
    EXPECT_EQ(sent, std::vector<float>{6.0f});
}

TEST(D20AcTargetTest, export_current_is_replayed_to_an_export_service) {
    for (const auto service : {ServiceCategory::AC_BPT, ServiceCategory::AC_DER_IEC, ServiceCategory::AC_DER_SAE}) {
        std::vector<float> sent;
        D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

        target.update(-10.0f);
        target.select(service);
        EXPECT_EQ(sent, std::vector<float>{-10.0f}) << service_category_to_string(service);
    }
}

TEST(D20AcTargetTest, reselection_after_clear_sends_the_current_after_the_clear) {
    std::vector<float> sent;
    D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

    target.select(ServiceCategory::AC);
    target.update(5.0f);
    target.clear();
    target.update(6.0f);
    target.select(ServiceCategory::AC);
    EXPECT_EQ(sent, (std::vector<float>{5.0f, 6.0f}));
}

TEST(D20AcTargetTest, two_updates_in_one_selection_are_sent_in_order) {
    std::vector<float> sent;
    D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

    target.select(ServiceCategory::AC_BPT);
    target.update(16.0f);
    target.update(-10.0f);
    EXPECT_EQ(sent, (std::vector<float>{16.0f, -10.0f}));
}

TEST(D20AcTargetTest, update_reports_the_selected_service) {
    D20AcTarget target([](float) {});

    EXPECT_FALSE(target.update(5.0f).has_value());
    target.select(ServiceCategory::DC);
    EXPECT_EQ(target.update(5.0f), ServiceCategory::DC);
    target.clear();
    EXPECT_FALSE(target.selected().has_value());
}

TEST(D20AcTargetTest, clear_does_not_wait_for_a_blocked_send) {
    std::promise<void> release;
    std::promise<void> entered;
    auto released = release.get_future().share();
    std::vector<float> sent;
    D20AcTarget target([&](float ampere) {
        entered.set_value();
        released.wait();
        sent.push_back(ampere);
    });

    target.update(5.0f);
    std::thread selecting([&target] { target.select(ServiceCategory::AC); });
    entered.get_future().wait();

    auto cleared = std::async(std::launch::async, [&target] { target.clear(); });
    const auto status = cleared.wait_for(std::chrono::milliseconds(100));
    release.set_value();
    selecting.join();
    EXPECT_EQ(status, std::future_status::ready);
}

TEST(D20AcTargetTest, clear_drops_targets_queued_behind_a_blocked_send) {
    std::promise<void> release;
    std::promise<void> entered;
    auto released = release.get_future().share();
    std::vector<float> sent;
    D20AcTarget target([&](float ampere) {
        if (sent.empty()) {
            entered.set_value();
            released.wait();
        }
        sent.push_back(ampere);
    });

    target.select(ServiceCategory::AC);
    std::thread first([&target] { target.update(5.0f); });
    entered.get_future().wait();
    target.update(6.0f);
    target.clear();
    release.set_value();
    first.join();
    EXPECT_EQ(sent, std::vector<float>{5.0f});
}

TEST(D20AcTargetTest, ac_target_power_scales_by_the_phases_of_the_direction) {
    types::evse_board_support::HardwareCapabilities caps{};
    caps.max_phase_count_import = 3;
    caps.max_phase_count_export = 1;

    EXPECT_FLOAT_EQ(module::ac_target_power_W(-10.0f, caps, 230.0), -2300.0f);
    EXPECT_FLOAT_EQ(module::ac_target_power_W(10.0f, caps, 230.0), 6900.0f);
}

} // namespace
