// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <everest/timer.hpp>
#include <everest/util/async/monitor.hpp>
#include <ocpp/v16/charge_point_state_machine.hpp>
#include <utils/error.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <string>

namespace ocpp_multi {

/// \brief Decides when, on which connector and as what an EVerest error is reported to libocpp for OCPP 1.6.
///
/// A connector is reported as faulted exactly while evse_manager/Inoperative is active for its EVSE.
///
/// Without Mode::causes_as_faults evse_manager/Inoperative itself is the fault, and every other error is reported as it
/// is. When the EvseManager updates evse_manager/Inoperative, the fault is updated if its fields changed.
///
/// With Mode::causes_as_faults the fault carries the fields of the errors evse_manager/Inoperative names in
/// caused_by, one fault per error. While none of these errors is known, evse_manager/Inoperative itself is the
/// fault. When evse_manager/Inoperative is updated, the faults of the errors it still names stay, those of the errors
/// it no longer names end, and the errors it names in addition become faults. A fault is a report of its own, next to
/// the report of the error: every error is held back for the hold time, so that an error that turns out to be a cause
/// in the meantime is only reported as a fault. That includes an error that is cleared while it is held: it stays
/// held, and is reported and cleared when its hold time has passed. An error that is still active when its fault ends
/// is held back as well, so that it is not reported if its clear is only on its way.
///
/// When an error other than evse_manager/Inoperative is updated, its report and the faults it is the cause of are
/// updated where the fields they are reported with changed. A held error takes over the update and is reported with it
/// when its hold time has passed.
///
/// libocpp forgets its errors when it is started. Between reset() and replay() the errors are only tracked, so that
/// libocpp is never told of an error it is about to forget, or that the reporter no longer accounts for.
class V16ErrorReporter {
public:
    struct Mode {
        bool causes_as_faults{false};
        std::chrono::milliseconds hold_time{0};
    };

    using convert_t = std::function<ocpp::v16::ErrorInfo(const Everest::error::Error&)>;
    using raised_t = std::function<void(std::int32_t, const ocpp::v16::ErrorInfo&)>;
    using cleared_t = std::function<void(std::int32_t, const std::string&)>;

    /// \param convert       fields an error is reported with
    /// \param convert_cause fields an error is reported with as the fault of its EVSE
    V16ErrorReporter(convert_t convert, convert_t convert_cause);

    void raise(std::int32_t evse_id, const Everest::error::Error& error, const Mode& mode, const raised_t& raised,
               const cleared_t& cleared);
    /// \brief Takes over the attributes an active error was updated with
    /// \param updated reports the changed fields of an error or fault libocpp knows
    void update(std::int32_t evse_id, const Everest::error::Error& error, const Mode& mode, const raised_t& raised,
                const raised_t& updated, const cleared_t& cleared);
    void clear(std::int32_t evse_id, const Everest::error::Error& error, const Mode& mode, const raised_t& raised,
               const cleared_t& cleared);

    /// \brief Reports the held errors whose hold time has passed at \p now
    void report_due(std::chrono::steady_clock::time_point now);

    /// \brief Forgets what was reported and drops the held errors, before libocpp is stopped or destroyed. Until
    /// replay() the errors are tracked, but not reported.
    void reset();
    /// \brief Reports every active error, after libocpp was started and lost its errors
    void replay(const Mode& mode, const raised_t& raised);

private:
    struct ActiveError {
        std::int32_t evse_id;
        Everest::error::Error error;
    };

    struct HeldError {
        std::chrono::steady_clock::time_point due;
        std::int32_t evse_id;
        Everest::error::Error error;
        raised_t raised;
        // set once the error is cleared: evse_manager/Inoperative can name it after that
        cleared_t cleared{};
        // the error was the fault of an EVSE: libocpp was told of it, and that the fault ended
        bool fault_ended{false};
    };

    // uuid libocpp knows each fault of an EVSE by, by the uuid of its cause; evse_manager/Inoperative itself has no
    // cause
    using EvseFaults = std::map<std::string, std::string>;

    struct State {
        std::map<std::string, ActiveError> active;
        std::list<HeldError> held;
        // errors libocpp knows by their own uuid, and the connector they were reported on
        std::map<std::string, std::int32_t> reported;
        std::map<std::int32_t, EvseFaults> faults;
        // libocpp is stopped or about to forget its errors
        bool suspended{false};
    };

    void forget_reports(State& state);
    void report(State& state, std::int32_t evse_id, const Everest::error::Error& error, const raised_t& raised);
    void update_reports(State& state, const Everest::error::Error& previous, const Everest::error::Error& error,
                        const raised_t& updated);
    /// \param changed_fields reports the fields of an evse_manager/Inoperative whose fields changed, null if they did
    ///                       not
    void raise_inoperative(State& state, std::int32_t evse_id, const Everest::error::Error& inoperative,
                           const Mode& mode, const raised_t* changed_fields, const raised_t& raised,
                           const cleared_t& cleared);
    void report_inoperative_itself(State& state, std::int32_t evse_id, const Everest::error::Error& inoperative,
                                   const raised_t& raised);
    void report_cause_fault(State& state, std::int32_t evse_id, const Everest::error::Error& cause,
                            const raised_t& raised);
    void end_faults(State& state, std::int32_t evse_id, const Mode& mode, const raised_t& raised,
                    const cleared_t& cleared);
    void report_after_its_fault(State& state, const std::string& cause_uuid, const Mode& mode, const raised_t& raised);
    void hold(State& state, HeldError entry);
    void arm_timer(const State& state);

    convert_t m_convert;
    convert_t m_convert_cause;
    everest::lib::util::monitor<State> m_state;
    // destroyed first: its callback uses the members above
    Everest::Timer<std::chrono::steady_clock> m_timer;
};

} // namespace ocpp_multi
