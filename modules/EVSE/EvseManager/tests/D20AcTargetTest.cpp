// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gtest/gtest.h>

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
        target.update(-10.0f);
        EXPECT_TRUE(sent.empty());

        target.select(service);
        EXPECT_EQ(sent, std::vector<float>{-10.0f}) << service_category_to_string(service);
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

} // namespace
