// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include <resume_policy.hpp>

using namespace ocpp_multi::resume_policy;
using ocpp::DateTime;
using ocpp::OcppProtocolVersion;
using ocpp::v2::BootReasonEnum;
using ocpp::v2::ChargingStateEnum;
using ocpp::v2::MeasurandEnum;
using ocpp::v2::MeterValue;
using ocpp::v2::ReadingContextEnum;
using ocpp::v2::ReasonEnum;
using ocpp::v2::SampledValue;

namespace {

const std::vector<BootReasonEnum> STATION_CAUSED_BOOT_REASONS{
    BootReasonEnum::ApplicationReset, BootReasonEnum::FirmwareUpdate, BootReasonEnum::LocalReset,
    BootReasonEnum::RemoteReset,      BootReasonEnum::ScheduledReset, BootReasonEnum::Triggered,
    BootReasonEnum::Watchdog};
const DateTime END_TIME{"2026-12-13T10:00:00Z"};

SampledValue energy_import(const float value) {
    SampledValue sampled_value;
    sampled_value.value = value;
    sampled_value.measurand = MeasurandEnum::Energy_Active_Import_Register;
    return sampled_value;
}

MeterValue meter_value(const std::vector<SampledValue>& sampled_values, const std::string& timestamp) {
    MeterValue value;
    value.timestamp = DateTime{timestamp};
    value.sampledValue = sampled_values;
    return value;
}

TEST(ResumePolicyTest, PositiveTimeoutAllowsResumption) {
    const auto policy = resumption_policy(600, true, 30);
    EXPECT_TRUE(policy.allow_resumption);
    EXPECT_EQ(policy.max_outage_s, 600);
    EXPECT_TRUE(policy.allow_energy_transfer);
    EXPECT_EQ(policy.random_delay_range_s, 30);
}

// E17.FR.01, E17.FR.20: transactions are ended after a restart
TEST(ResumePolicyTest, ZeroTimeoutForbidsResumption) {
    const auto policy = resumption_policy(0, true, 0);
    EXPECT_FALSE(policy.allow_resumption);
    EXPECT_EQ(policy.max_outage_s, 0);
}

TEST(ResumePolicyTest, NegativeValuesCountAsZero) {
    const auto policy = resumption_policy(-1, false, -5);
    EXPECT_FALSE(policy.allow_resumption);
    EXPECT_EQ(policy.max_outage_s, 0);
    EXPECT_FALSE(policy.allow_energy_transfer);
    EXPECT_EQ(policy.random_delay_range_s, 0);
}

TEST(ResumePolicyTest, TxResumedIsReportedWithOcpp21Only) {
    EXPECT_TRUE(report_tx_resumed(OcppProtocolVersion::v21));
    EXPECT_FALSE(report_tx_resumed(OcppProtocolVersion::v201));
    EXPECT_FALSE(report_tx_resumed(OcppProtocolVersion::v16));
}

// Not connected yet: libocpp adapts the queued event if the CSMS selects OCPP 2.0.1
TEST(ResumePolicyTest, TxResumedIsReportedWhileNotConnected) {
    EXPECT_TRUE(report_tx_resumed(OcppProtocolVersion::Unknown));
}

TEST(ResumePolicyTest, PowerUpAndUnknownEndWithPowerLoss) {
    EXPECT_EQ(stop_reason_after_restart(BootReasonEnum::PowerUp), ReasonEnum::PowerLoss);
    EXPECT_EQ(stop_reason_after_restart(BootReasonEnum::Unknown), ReasonEnum::PowerLoss);
}

TEST(ResumePolicyTest, RestartsCausedByTheStationEndWithReboot) {
    for (const auto boot_reason : STATION_CAUSED_BOOT_REASONS) {
        EXPECT_EQ(stop_reason_after_restart(boot_reason), ReasonEnum::Reboot);
    }
}

TEST(ResumePolicyTest, DifferentEvKeepsStopReasonOther) {
    EXPECT_EQ(stop_reason_after_restart(BootReasonEnum::PowerUp, ReasonEnum::Other), ReasonEnum::Other);
    EXPECT_EQ(stop_reason_after_restart(BootReasonEnum::Watchdog, ReasonEnum::Other), ReasonEnum::Other);
}

TEST(ResumePolicyTest, EvLeftDuringTheRestartKeepsStopReasonEVDisconnected) {
    EXPECT_EQ(stop_reason_after_restart(BootReasonEnum::RemoteReset, ReasonEnum::EVDisconnected),
              ReasonEnum::EVDisconnected);
    EXPECT_EQ(stop_reason_after_restart(BootReasonEnum::PowerUp, ReasonEnum::EVDisconnected),
              ReasonEnum::EVDisconnected);
}

// EvseManager knows that the system kept its power, e.g. EVerest crashed (E17.FR.22)
TEST(ResumePolicyTest, RebootReportedByEvseManagerIsKept) {
    EXPECT_EQ(stop_reason_after_restart(BootReasonEnum::PowerUp, ReasonEnum::Reboot), ReasonEnum::Reboot);
    EXPECT_EQ(stop_reason_after_restart(BootReasonEnum::Unknown, ReasonEnum::Reboot), ReasonEnum::Reboot);
}

// A watchdog or a reset looks like a power loss to EvseManager; the boot reason tells them apart
TEST(ResumePolicyTest, PowerLossReportedByEvseManagerIsARebootIfTheStationCausedIt) {
    for (const auto boot_reason : STATION_CAUSED_BOOT_REASONS) {
        EXPECT_EQ(stop_reason_after_restart(boot_reason, ReasonEnum::PowerLoss), ReasonEnum::Reboot);
    }
    EXPECT_EQ(stop_reason_after_restart(BootReasonEnum::PowerUp, ReasonEnum::PowerLoss), ReasonEnum::PowerLoss);
    EXPECT_EQ(stop_reason_after_restart(BootReasonEnum::Unknown, ReasonEnum::PowerLoss), ReasonEnum::PowerLoss);
}

TEST(ResumePolicyTest, ReasonOfARequestedStopIsKept) {
    for (const auto reason : {ReasonEnum::Remote, ReasonEnum::ImmediateReset, ReasonEnum::Local}) {
        EXPECT_EQ(stop_reason_after_restart(BootReasonEnum::Unknown, reason), reason);
        EXPECT_EQ(stop_reason_after_restart(BootReasonEnum::RemoteReset, reason), reason);
        EXPECT_TRUE(stop_was_requested(reason));
    }
    for (const auto reason :
         {ReasonEnum::PowerLoss, ReasonEnum::Reboot, ReasonEnum::Other, ReasonEnum::EVDisconnected}) {
        EXPECT_FALSE(stop_was_requested(reason));
    }
}

TEST(ResumePolicyTest, TriggerReasonIsAbnormalCondition) {
    EXPECT_EQ(trigger_reason_after_restart(), ocpp::v2::TriggerReasonEnum::AbnormalCondition);
}

TEST(ResumePolicyTest, ReadingAfterTheRestartIsTheEndValue) {
    const auto end = end_meter_value(meter_value({energy_import(1010.0F)}, "2026-12-13T10:05:00Z"), END_TIME);

    EXPECT_EQ(end.timestamp, END_TIME);
    ASSERT_EQ(end.sampledValue.size(), 1);
    EXPECT_FLOAT_EQ(end.sampledValue.at(0).value, 1010.0F);
    EXPECT_EQ(end.sampledValue.at(0).context, ReadingContextEnum::Transaction_End);
}

TEST(ResumePolicyTest, AllSampledValuesGetContextTransactionEnd) {
    auto export_value = energy_import(20.0F);
    export_value.measurand = MeasurandEnum::Energy_Active_Export_Register;
    export_value.context = ReadingContextEnum::Sample_Periodic;

    const auto end =
        end_meter_value(meter_value({energy_import(1010.0F), export_value}, "2026-12-13T10:05:00Z"), END_TIME);

    ASSERT_EQ(end.sampledValue.size(), 2);
    for (const auto& sampled_value : end.sampledValue) {
        EXPECT_EQ(sampled_value.context, ReadingContextEnum::Transaction_End);
    }
}

TEST(ResumePolicyTest, WithoutReadingTheEndValueIsEmpty) {
    const auto end = end_meter_value(std::nullopt, END_TIME);

    EXPECT_EQ(end.timestamp, END_TIME);
    EXPECT_TRUE(end.sampledValue.empty());
}

TEST(ResumePolicyTest, SignedRecordsOfTheInterruptedPartGetTheirContexts) {
    ocpp::v2::SignedMeterValue start;
    start.signedMeterData = "start record";
    start.encodingMethod = "OCMF";
    ocpp::v2::SignedMeterValue interrupted;
    interrupted.signedMeterData = "interrupted record";
    interrupted.encodingMethod = "OCMF";

    const auto values = signed_interruption_values(1234.0F, END_TIME, start, interrupted);

    ASSERT_TRUE(values.has_value());
    EXPECT_EQ(values->timestamp, END_TIME);
    ASSERT_EQ(values->sampledValue.size(), 2);
    const auto& start_value = values->sampledValue.at(0);
    EXPECT_EQ(start_value.context, ReadingContextEnum::Transaction_Begin);
    EXPECT_EQ(start_value.signedMeterValue->signedMeterData.get(), "start record");
    const auto& interrupted_value = values->sampledValue.at(1);
    EXPECT_EQ(interrupted_value.context, ReadingContextEnum::Interruption_Begin);
    EXPECT_EQ(interrupted_value.measurand, MeasurandEnum::Energy_Active_Import_Register);
    EXPECT_FLOAT_EQ(interrupted_value.value, 1234.0F);
    EXPECT_EQ(interrupted_value.signedMeterValue->signedMeterData.get(), "interrupted record");
}

TEST(ResumePolicyTest, OnlyTheInterruptedRecordIsSentWithoutStartRecord) {
    ocpp::v2::SignedMeterValue interrupted;
    interrupted.signedMeterData = "interrupted record";

    const auto values = signed_interruption_values(1234.0F, END_TIME, std::nullopt, interrupted);

    ASSERT_TRUE(values.has_value());
    ASSERT_EQ(values->sampledValue.size(), 1);
    EXPECT_EQ(values->sampledValue.at(0).context, ReadingContextEnum::Interruption_Begin);
}

TEST(ResumePolicyTest, NoSignedRecordsNoValues) {
    EXPECT_FALSE(signed_interruption_values(1234.0F, END_TIME, std::nullopt, std::nullopt).has_value());
}

TEST(ResumePolicyTest, ResumedWithEnergyTransferKeepsTheStateBeforeTheRestart) {
    EXPECT_EQ(resumed_charging_state(ChargingStateEnum::Charging, false), ChargingStateEnum::Charging);
    EXPECT_EQ(resumed_charging_state(ChargingStateEnum::SuspendedEV, false), ChargingStateEnum::SuspendedEV);
    EXPECT_EQ(resumed_charging_state(ChargingStateEnum::EVConnected, false), ChargingStateEnum::EVConnected);
}

// e.g. the pause before a Reset ImmediateAndResume (B13), resumed with energy transfer
TEST(ResumePolicyTest, PauseOfTheEvseBeforeTheRestartDoesNotSurviveIt) {
    EXPECT_EQ(resumed_charging_state(ChargingStateEnum::SuspendedEVSE, false), ChargingStateEnum::Charging);
}

// no energy transfer allowed (E17.FR.12) or during the random delay (E17.FR.18)
TEST(ResumePolicyTest, PausedByEvseSuspendsByEVSE) {
    EXPECT_EQ(resumed_charging_state(ChargingStateEnum::Charging, true), ChargingStateEnum::SuspendedEVSE);
    EXPECT_EQ(resumed_charging_state(ChargingStateEnum::SuspendedEV, true), ChargingStateEnum::SuspendedEVSE);
    EXPECT_EQ(resumed_charging_state(ChargingStateEnum::SuspendedEVSE, true), ChargingStateEnum::SuspendedEVSE);
    EXPECT_EQ(resumed_charging_state(ChargingStateEnum::EVConnected, true), ChargingStateEnum::EVConnected);
}

TEST(ResumePolicyTest, IdleOrUnknownStateResumesAsEVConnected) {
    EXPECT_EQ(resumed_charging_state(ChargingStateEnum::Idle, false), ChargingStateEnum::EVConnected);
    EXPECT_EQ(resumed_charging_state(ChargingStateEnum::Idle, true), ChargingStateEnum::EVConnected);
    EXPECT_EQ(resumed_charging_state(std::nullopt, true), ChargingStateEnum::EVConnected);
    EXPECT_EQ(resumed_charging_state(std::nullopt, false), ChargingStateEnum::EVConnected);
}

} // namespace
