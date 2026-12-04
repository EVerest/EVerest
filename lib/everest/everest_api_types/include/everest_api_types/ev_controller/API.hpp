// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include "car_profile.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace everest::lib::API::V1_0::types::ev_controller {

// NOLINTBEGIN(performance-enum-size): matches trunk's API types convention
enum class ChargeMode {
    AcIec,
    AcIso2,
    AcIsoD20,
    AcIsoD20DerIec,
    AcIsoD20DerSae,
    DcIso2,
    DcIsoD20,
};

enum class DerFlavor {
    IEC,
    SAE,
};

enum class PaymentOption {
    ExternalPayment,
    Contract,
};

enum class FaultType {
    InletLock,
    V2GTimeout,
    Internal,
    ChargerFault,
};

enum class IsoSessionEventKind {
    PowerReady,
    StopFromCharger,
    PauseFromCharger,
    V2GFinished,
    DcPowerOn,
};

enum class CommandAckStatus {
    Accepted,
    Rejected,
};

// Mirrors values of internal ::types::board_support_common::Event.
enum class BspEventKind {
    A,
    B,
    C,
    D,
    E,
    F,
    PowerOn,
    PowerOff,
    Disconnected,
};

// Mirrors values of internal ::types::slac::State.
enum class SlacStateKind {
    Unmatched,
    Matching,
    Matched,
};

enum class PowerFlow {
    NoPath,
    AwaitingPower,
    Charging,
    Held,
    Discharging,
};
// NOLINTEND(performance-enum-size)

// 1:1 with types::iso15118::DcEvBPTParameters
struct BptParams {
    float discharge_max_current_limit; // [A]
    float discharge_max_power_limit;   // [W]
    float discharge_target_current;    // [A]
    float discharge_minimal_soc;       // [%]
};

struct SetChargingCurrentParams {
    float current_a;
    bool three_phases;
    std::optional<int32_t> ramp_ms;
};

// Override the values the EV reports to the charger. Fields without an override track the delivered values.
struct SetPresentValuesParams {
    std::optional<float> present_voltage;      // [V] overrides the delivered DC voltage
    std::optional<float> present_active_power; // [W] overrides the integrated active power
};

// Abort skips the SessionStop exchange. The default requests a clean stop.
struct StopSessionParams {
    bool abort{false};
};

struct BcbToggleParams {
    // Number of B-C-B round-trips. Defaults to three (six CP edges).
    std::optional<int32_t> count;
};

// NOLINTBEGIN(performance-enum-size): matches trunk's API types convention
enum class DerControlSource {
    ChargeParameterDiscovery,
    ChargeLoop,
};
// NOLINTEND(performance-enum-size)

struct DerNegotiatedFunctions {
    DerFlavor flavor;
    std::vector<std::string> functions;
};

struct DerControl {
    DerFlavor flavor;
    DerControlSource source;
    std::optional<bool> permit_service;
    std::optional<std::vector<std::string>> enabled_functions;
    std::optional<std::vector<std::string>> problems;
    std::optional<float> dso_q_setpoint;
    std::optional<float> dso_cos_phi_setpoint;
};

struct EvInfo {
    float soc_pct;
    float battery_capacity_wh;
    float battery_charge_wh;
    float target_current_a;
    float target_voltage_v;
    PowerFlow power_flow{PowerFlow::NoPath};
};

struct IsoSessionEvent {
    IsoSessionEventKind kind;
    std::optional<float> dc_voltage_v;
    std::optional<float> dc_current_a;
};

struct BspEvent {
    BspEventKind event;
};

struct SlacState {
    SlacStateKind state;
};

struct FaultReport {
    FaultType type;
    std::optional<std::string> message;
    std::optional<float> rcd_mA;
    std::optional<LockFailure> reason{};
};

struct CommandAck {
    std::string command;
    CommandAckStatus status;
    std::optional<std::string> reason;
    std::optional<std::string> request_id{};
};

struct CarProfilePatch {
    nlohmann::json edits = nlohmann::json::object();
    std::optional<std::string> request_id{};
};

} // namespace everest::lib::API::V1_0::types::ev_controller
