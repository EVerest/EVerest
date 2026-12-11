// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

/*
 The ErrorHandling class handles all errors from BSP/ConnectorLock etc
 and classifies them for charging:

 If we can continue charging despite the error, we treat them as warnings and do not track them here. If e.g. the BSP
 raises a high temperature error it needs to limit the output power by itself.

 The decision whether an error requires a replug or not to clear depends on the reporting module. It will need to clear
 them at the appropriate time.
*/

#ifndef SRC_ERROR_HANDLING_H_
#define SRC_ERROR_HANDLING_H_

#include "ld-ev.hpp"

#include <chrono>
#include <list>
#include <mutex>
#include <queue>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

#include <everest/util/async/monitor.hpp>

#include <generated/interfaces/ISO15118_charger/Interface.hpp>
#include <generated/interfaces/ac_rcd/Interface.hpp>
#include <generated/interfaces/connector_lock/Interface.hpp>
#include <generated/interfaces/evse_board_support/Interface.hpp>
#include <generated/interfaces/evse_manager/Implementation.hpp>
#include <generated/interfaces/evse_manager/Interface.hpp>
#include <generated/interfaces/isolation_monitor/Interface.hpp>
#include <generated/interfaces/over_voltage_monitor/Interface.hpp>
#include <generated/interfaces/power_supply_DC/Interface.hpp>
#include <generated/interfaces/powermeter/Interface.hpp>
#include <generated/interfaces/slac/Interface.hpp>
#include <sigslot/signal.hpp>

#include "Timeout.hpp"
#include "utils/thread.hpp"

namespace module {

class EvseManager;

// ErrorHandling events
enum class ErrorHandlingEvents : std::uint8_t {
    ForceErrorShutdown,
    ForceEmergencyShutdown,
    AllErrorsPreventingChargingCleared,
    AllErrorCleared
};

enum class ShutdownType {
    None,
    ErrorShutdown,
    EmergencyShutdown
};

// Error types that do not block charging, per source. error_classification.yaml publishes the same lists.
struct IgnoreErrors {
    using ErrorList = std::list<Everest::error::ErrorType>;
    // p_evse. We need to ignore Inoperative here as this is the result of this check.
    ErrorList evse{"evse_manager/Inoperative"};
    ErrorList bsp{"evse_board_support/MREC3HighTemperature", "evse_board_support/MREC18CableOverTempDerate",
                  "evse_board_support/VendorWarning", "ac_rcd/VendorWarning"};
    ErrorList connector_lock{"connector_lock/VendorWarning"};
    ErrorList ac_rcd{"ac_rcd/VendorWarning"};
    ErrorList imd{"isolation_monitor/VendorWarning"};
    ErrorList powersupply{"power_supply_DC/VendorWarning"};
    ErrorList powermeter{"powermeter/VendorWarning"};
    ErrorList slac{"generic/VendorWarning"};
    ErrorList hlc{"generic/VendorWarning"};
    ErrorList over_voltage_monitor{"over_voltage_monitor/VendorWarning"};
};
extern const IgnoreErrors ignore_errors;

class ErrorHandling {

public:
    // We need the r_bsp reference to be able to talk to the bsp driver module
    explicit ErrorHandling(const std::unique_ptr<evse_board_supportIntf>& r_bsp,
                           const std::vector<std::unique_ptr<ISO15118_chargerIntf>>& r_hlc,
                           const std::vector<std::unique_ptr<connector_lockIntf>>& r_connector_lock,
                           const std::vector<std::unique_ptr<ac_rcdIntf>>& r_ac_rcd,
                           const std::unique_ptr<evse_managerImplBase>& _p_evse,
                           const std::vector<std::unique_ptr<isolation_monitorIntf>>& _r_imd,
                           const std::vector<std::unique_ptr<power_supply_DCIntf>>& _r_powersupply,
                           const std::vector<std::unique_ptr<powermeterIntf>>& _r_powermeter,
                           const std::vector<std::unique_ptr<slacIntf>>& _r_slac,
                           const std::vector<std::unique_ptr<over_voltage_monitorIntf>>& _r_over_voltage_monitor,
                           bool _inoperative_error_use_vendor_id);

    // Signal that error set has changed. Bool argument is true if it is preventing charging at the moment and false if
    // charging can continue.
    sigslot::signal<ErrorHandlingEvents> signal_error;
    // Signal that all errors are cleared (both those preventing charging and not)
    sigslot::signal<> signal_all_errors_cleared;

    void raise_overcurrent_error(const std::string& description);
    void clear_overcurrent_error();

    void raise_over_voltage_error(Everest::error::Severity severity, const std::string& description);
    void clear_over_voltage_error();

    void raise_internal_error(const std::string& description);
    void clear_internal_error();

    void raise_authorization_timeout_error(const std::string& description);
    void clear_authorization_timeout_error();

    void raise_connector_lock_confirmation_timeout_error(const std::string& description);
    void clear_connector_lock_confirmation_timeout_error();

    void raise_powermeter_transaction_start_failed_error(const std::string& description);
    void clear_powermeter_transaction_start_failed_error();

    void raise_isolation_resistance_fault(const std::string& description, const std::string& sub_type);
    void clear_isolation_resistance_fault(const std::string& sub_type);

    void raise_cable_check_fault(const std::string& description);
    void clear_cable_check_fault();

    void raise_voltage_plausibility_fault(const std::string& description);
    void clear_voltage_plausibility_fault();

protected:
    // Orders errors by (type, sub_type) only, so inoperative_causes tracks the identity of the active fatal set
    // regardless of detection order.
    struct ErrorCauseLess {
        bool operator()(const Everest::error::Error& a, const Everest::error::Error& b) const {
            return std::tie(a.type, a.sub_type) < std::tie(b.type, b.sub_type);
        }
    };
    using InoperativeCauses = std::set<Everest::error::Error, ErrorCauseLess>;

    void raise_inoperative_error(const std::vector<Everest::error::Error>& causes,
                                 InoperativeCauses& inoperative_causes);

private:
    void process_error();
    void clear_inoperative_error(InoperativeCauses& inoperative_causes);
    std::vector<Everest::error::Error> errors_prevent_charging();

    const std::unique_ptr<evse_board_supportIntf>& r_bsp;
    const std::vector<std::unique_ptr<ISO15118_chargerIntf>>& r_hlc;
    const std::vector<std::unique_ptr<connector_lockIntf>>& r_connector_lock;
    const std::vector<std::unique_ptr<ac_rcdIntf>>& r_ac_rcd;
    const std::unique_ptr<evse_managerImplBase>& p_evse;
    const std::vector<std::unique_ptr<isolation_monitorIntf>>& r_imd;
    const std::vector<std::unique_ptr<power_supply_DCIntf>>& r_powersupply;
    const std::vector<std::unique_ptr<powermeterIntf>>& r_powermeter;
    const std::vector<std::unique_ptr<slacIntf>>& r_slac;
    const std::vector<std::unique_ptr<over_voltage_monitorIntf>>& r_over_voltage_monitor;
    const bool inoperative_error_use_vendor_id;

    // The fatal causes the raised Inoperative error currently describes; empty while Inoperative is not raised. Used
    // to refresh that error when the active fatal set changes. The monitor bundles the state with the mutex that
    // guards it: process_error() holds the handle across the whole read-compare-clear-raise sequence, which runs from
    // every requirement's error callbacks (potentially on different threads). Passing the guarded set explicitly into
    // raise_/clear_inoperative_error() also makes it impossible to mutate it without holding the lock.
    everest::lib::util::monitor<InoperativeCauses> inoperative_causes;
};

} // namespace module

#endif // SRC_BSP_STATE_MACHINE_H_
