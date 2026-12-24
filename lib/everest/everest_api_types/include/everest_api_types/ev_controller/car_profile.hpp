// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

namespace everest::lib::API::V1_0::types::ev_controller {
struct CurvePoint {
    int32_t t_offset_ms; // offset from when the curve started playing
                         // (rebased on loop), not from session start
    float current_a;     // commanded current at this point
    bool three_phases;
    std::optional<int32_t> ramp_ms; // if set, linearly ramp from current
                                    // value to current_a over ramp_ms;
                                    // otherwise instantaneous step
};

struct ChargingCurve {
    std::vector<CurvePoint> points; // monotonically increasing t_offset_ms
    bool loop{false};               // repeat curve from t=0 after last point

    // Validating factory: returns nullopt when points is empty or t_offset_ms
    // is not strictly monotonic. The public constructor stays unvalidated so
    // direct aggregate initialization remains possible; this factory is the
    // recommended entry point and is used by from_json.
    static std::optional<ChargingCurve> make(std::vector<CurvePoint> points, bool loop);
};

enum class CarProtocol {
    ISO15118_20,
    ISO15118_2,
    DIN70121,
    IEC61851
};

enum class CarService {
    DC,
    AC,
    DC_BPT,
    AC_BPT,
    MCS,
    MCS_BPT,
    AC_DER_IEC,
    AC_DER_SAE
};

enum class CarPayment {
    Contract,
    EIM
};

enum class CarMode {
    Conformant
};

enum class CarInlet {
    Combo,
    AC,
    DC,
    MCS
};

enum class InletLockPolicy {
    LockOnPlug,
    LockBeforePower,
    None
};

enum class AcHlcTrigger {
    NominalOrFallback,
    FivePercentOnly
};

enum class IsoPwmOff {
    DropToB,
    HoldC
};

enum class AtTarget {
    Stop,
    Idle
};

enum class ProtocolFault {
    Off,
    UnofferedEnergyService,
    UnofferedPayment
};

enum class LockFaultReport {
    SessionStop,
    CableCheck
};

enum class ControlMode {
    Dynamic,
    Scheduled
};

enum class LockPhase {
    Unknown,
    Unlocked,
    Locking,
    Locked,
    Unlocking,
    LockFailed,
    UnlockFailed
};

enum class LockFeedback {
    Unknown,
    Unlocked,
    Locked
};

enum class LockConfirmation {
    Pending,
    TrustedCommand,
    Feedback,
    Bypassed
};

enum class LockFailure {
    InletLockFailed,
    InletUnlockFailed
};

enum class LockRelease {
    Proven,
    Forced
};

enum class State {
    Disabled,
    Unplugged,
    Plugged,
    SlacMatching,
    V2GNegotiating,
    AcBasic,
    Charging,
    Stopping,
    Done,
    NoCommonMode,
    Faulted
};

enum class Substate {
    SAP,
    Auth20,
    Discovery20,
    Detail20,
    Discovery2,
    Payment2,
    CertificateProbe,
    Selected,
    AwaitPwm,
    Transfer,
    Paused,
    BcbToggling,
    ChargingPwmPaused,
    ChargerPaused,
    ChargerFault
};

enum class MismatchReason {
    NoHlcOffer,
    SlacFailed,
    NoCommonProtocol,
    NoCommonService,
    NoCommonPayment
};

enum class DerFunction {
    OverFrequencyWattMode,
    UnderFrequencyWattMode,
    VoltWattMode,
    VoltVarMode,
    WattVarMode,
    WattCosPhiMode,
    DSOQSetpointProvision,
    DSOCosPhiSetpointProvision,
    DCInjectionRestriction,
    ZeroCurrentMode,
    OverVoltageFaultRideThroughMode,
    UnderVoltageFaultRideThroughMode
};

bool compatible(CarProtocol protocol, CarService service, CarInlet inlet);

struct SocCurvePoint {
    float soc_pct{};
    float current_fraction{};
};

struct CarBattery {
    float capacity_wh{};
    float initial_soc_pct{};
    float target_soc_pct{};
    float discharge_min_soc_pct{20};
    std::optional<std::vector<SocCurvePoint>> soc_curve{};
};

struct CarDer {
    std::vector<DerFunction> iec_functions{DerFunction::DSOQSetpointProvision, DerFunction::DSOCosPhiSetpointProvision};
    bool stop_on_unsupported_functions{true};
    int32_t cpd_rounds{1};
    bool stop_on_invalid_control{false};
};

struct CarAc {
    float nominal_voltage{};
    float voltage_min{};
    float voltage_max{};
    float max_current_a{};
    int32_t phases{};
    std::optional<float> charging_current_a{};
    float min_current_a{10};
    float max_charge_power_w{11040};
    float min_charge_power_w{4140};
    float max_discharge_power_w{11040};
    float min_discharge_power_w{4140};
    CarDer der{};
};

struct CarDc {
    float max_current_a{};
    float max_power_w{};
    float voltage_min{};
    float voltage_max{};
    float target_current_a{};
    float target_voltage_v{};
    float max_discharge_current_a{300};
    float max_discharge_power_w{150000};
    float min_discharge_power_w{0};
    float discharge_target_current_a{5};
};

struct CarSession {
    int32_t departure_time_s{86400};
    int32_t e_amount_wh{0};
    ControlMode control_mode{ControlMode::Dynamic};
    bool pnc_force_cert_install{false};
    std::optional<ChargingCurve> curve{};
};

struct BehaviorSet {
    InletLockPolicy inlet_lock{InletLockPolicy::LockOnPlug};
    int32_t slac_fallback_s{20};
    AcHlcTrigger ac_hlc_trigger{AcHlcTrigger::NominalOrFallback};
    IsoPwmOff on_pwm_off_during_iso{IsoPwmOff::HoldC};
    AtTarget at_target{AtTarget::Stop};
    ProtocolFault protocol_fault{ProtocolFault::Off};
    LockFaultReport lock_fault_report{LockFaultReport::SessionStop};
};

struct CarProfile {
    CarMode mode{};
    std::vector<CarProtocol> protocols{};
    std::vector<CarService> services{};
    std::vector<CarPayment> payment{};
    CarInlet inlet{};
    CarBattery battery{};
    CarAc ac{};
    CarDc dc{};
    CarSession session{};
    BehaviorSet behaviors{};
};

struct Selected {
    CarProtocol protocol{};
    CarService service{};
    std::optional<CarPayment> payment{};
};

struct StateReport {
    State state{};
    std::optional<Substate> substate{};
};

struct NoCommonMode {
    MismatchReason reason{};
};

struct InletLockReport {
    LockPhase state{};
    LockFeedback lock_state{};
    LockConfirmation confirmation{};
    bool bypassed{};
    std::optional<LockFailure> reason{};
    std::optional<LockRelease> release{};
};

struct BehaviorsPatch {
    nlohmann::json edits = nlohmann::json::object();
};
struct ResetCar {};
struct ForceUnlock {};

using FsmState = StateReport;
} // namespace everest::lib::API::V1_0::types::ev_controller
