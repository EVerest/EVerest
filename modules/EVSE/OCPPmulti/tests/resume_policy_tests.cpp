// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gtest/gtest.h>

#include <vector>

#include <resume_policy.hpp>

using namespace ocpp_multi::resume_policy;
using ocpp::OcppProtocolVersion;

namespace {

const std::vector<OcppProtocolVersion> BOTH_VERSIONS{OcppProtocolVersion::v201, OcppProtocolVersion::v21};

TEST(ResumePolicyTest, PositiveTimeoutAllowsResumption) {
    const auto policy = ocpp21_policy(600, true, 30);
    EXPECT_TRUE(policy.allow_resumption);
    EXPECT_EQ(policy.max_outage_s, 600);
    EXPECT_TRUE(policy.allow_energy_transfer);
    EXPECT_EQ(policy.random_delay_range_s, 30);
}

// E17.FR.01, E17.FR.20: transactions are ended after a restart
TEST(ResumePolicyTest, ZeroTimeoutForbidsResumption) {
    const auto policy = ocpp21_policy(0, true, 0);
    EXPECT_FALSE(policy.allow_resumption);
    EXPECT_EQ(policy.max_outage_s, 0);
}

TEST(ResumePolicyTest, NegativeValuesCountAsZero) {
    const auto policy = ocpp21_policy(-1, false, -5);
    EXPECT_FALSE(policy.allow_resumption);
    EXPECT_EQ(policy.max_outage_s, 0);
    EXPECT_FALSE(policy.allow_energy_transfer);
    EXPECT_EQ(policy.random_delay_range_s, 0);
}

TEST(ResumePolicyTest, ResumeTransactionsOnBootResumesWithEnergyTransferAndWithoutLimits) {
    const auto policy = resume_transactions_on_boot_policy(true);
    EXPECT_TRUE(policy.allow_resumption);
    EXPECT_TRUE(policy.allow_energy_transfer);
    EXPECT_EQ(policy.max_outage_s, 0);
    EXPECT_EQ(policy.random_delay_range_s, 0);
    EXPECT_FALSE(resume_transactions_on_boot_policy(false).allow_resumption);
}

TEST(ResumePolicyTest, TxCtrlrPolicyAppliesWithOcpp21) {
    const auto pushed = policy_for_ocpp_version(ocpp21_policy(60, false, 10), resume_transactions_on_boot_policy(true),
                                                OcppProtocolVersion::v21, BOTH_VERSIONS);
    EXPECT_EQ(pushed, ocpp21_policy(60, false, 10));
}

// The TxCtrlr resumption variables do not exist in OCPP 2.0.1
TEST(ResumePolicyTest, ResumeTransactionsOnBootAppliesWithOcpp201) {
    const auto pushed = policy_for_ocpp_version(ocpp21_policy(60, false, 10), resume_transactions_on_boot_policy(true),
                                                OcppProtocolVersion::v201, BOTH_VERSIONS);
    EXPECT_EQ(pushed, resume_transactions_on_boot_policy(true));
}

TEST(ResumePolicyTest, WithoutResumptionTimeoutResumeTransactionsOnBootAppliesWithOcpp21) {
    const auto pushed = policy_for_ocpp_version(std::nullopt, resume_transactions_on_boot_policy(false),
                                                OcppProtocolVersion::v21, BOTH_VERSIONS);
    EXPECT_EQ(pushed, resume_transactions_on_boot_policy(false));
}

TEST(ResumePolicyTest, NotConnectedTheSupportedVersionsDecide) {
    const auto ocpp21 = ocpp21_policy(60, false, 10);
    const auto on_boot = resume_transactions_on_boot_policy(false);
    EXPECT_EQ(policy_for_ocpp_version(ocpp21, on_boot, OcppProtocolVersion::Unknown, {OcppProtocolVersion::v21}),
              ocpp21);
    EXPECT_EQ(policy_for_ocpp_version(ocpp21, on_boot, OcppProtocolVersion::Unknown, {OcppProtocolVersion::v201}),
              on_boot);
    // the policy of the last connection stays
    EXPECT_FALSE(policy_for_ocpp_version(ocpp21, on_boot, OcppProtocolVersion::Unknown, BOTH_VERSIONS).has_value());
}

TEST(ResumePolicyTest, NotConnectedWithBothVersionsAPolicyBothAgreeOnIsSent) {
    const auto on_boot = resume_transactions_on_boot_policy(true);
    EXPECT_EQ(policy_for_ocpp_version(std::nullopt, on_boot, OcppProtocolVersion::Unknown, BOTH_VERSIONS), on_boot);
    EXPECT_EQ(policy_for_ocpp_version(on_boot, on_boot, OcppProtocolVersion::Unknown, BOTH_VERSIONS), on_boot);
}

} // namespace
