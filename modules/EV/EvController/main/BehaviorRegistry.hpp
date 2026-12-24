// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <everest_api_types/ev_controller/car_profile.hpp>
#include <string_view>

namespace module {
namespace car_api = everest::lib::API::V1_0::types::ev_controller;
using BehaviorSet = car_api::BehaviorSet;
enum class BehaviorHook {
    AcHlcStart,
    SlacStart,
    IsoPwmOff,
    BatteryTarget,
    InletLockDecision,
    IsoStart,
    IsoLockFaultReport
};
template <BehaviorHook> struct BehaviorBinding;
template <> struct BehaviorBinding<BehaviorHook::AcHlcStart> {
    static constexpr auto member = &BehaviorSet::ac_hlc_trigger;
    static constexpr std::string_view key = "ac_hlc_trigger";
};
template <> struct BehaviorBinding<BehaviorHook::SlacStart> {
    static constexpr auto member = &BehaviorSet::slac_fallback_s;
    static constexpr std::string_view key = "slac_fallback_s";
};
template <> struct BehaviorBinding<BehaviorHook::IsoPwmOff> {
    static constexpr auto member = &BehaviorSet::on_pwm_off_during_iso;
    static constexpr std::string_view key = "on_pwm_off_during_iso";
};
template <> struct BehaviorBinding<BehaviorHook::BatteryTarget> {
    static constexpr auto member = &BehaviorSet::at_target;
    static constexpr std::string_view key = "at_target";
};
template <> struct BehaviorBinding<BehaviorHook::InletLockDecision> {
    static constexpr auto member = &BehaviorSet::inlet_lock;
    static constexpr std::string_view key = "inlet_lock";
};
template <> struct BehaviorBinding<BehaviorHook::IsoStart> {
    static constexpr auto member = &BehaviorSet::protocol_fault;
    static constexpr std::string_view key = "protocol_fault";
};
template <> struct BehaviorBinding<BehaviorHook::IsoLockFaultReport> {
    static constexpr auto member = &BehaviorSet::lock_fault_report;
    static constexpr std::string_view key = "lock_fault_report";
};
template <BehaviorHook hook> auto sample_behavior(const BehaviorSet& behaviors) {
    return behaviors.*BehaviorBinding<hook>::member;
}

// The car behaviors an ISO session start samples.
struct IsoStartBehaviors {
    car_api::ProtocolFault protocol_fault{car_api::ProtocolFault::Off};
    car_api::LockFaultReport lock_fault_report{car_api::LockFaultReport::SessionStop};
};
} // namespace module
