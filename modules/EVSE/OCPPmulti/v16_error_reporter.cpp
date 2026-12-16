// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "v16_error_reporter.hpp"

#include <everest/ocpp_module_common/error_handling.hpp>

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

namespace ocpp_multi {

namespace {

using Everest::error::Error;
using ocpp_module_common::EVSE_MANAGER_INOPERATIVE_ERROR;

// key of the fault that is evse_manager/Inoperative itself
const std::string NO_CAUSE;

bool is_inoperative(const Error& error) {
    return error.type == EVSE_MANAGER_INOPERATIVE_ERROR;
}

bool names(const Error& inoperative, const Error& error) {
    return std::find(inoperative.caused_by.begin(), inoperative.caused_by.end(), error.uuid) !=
           inoperative.caused_by.end();
}

// libocpp ignores an error it already knows, so the fault needs a uuid of its own next to the report of its cause
std::string fault_uuid(const std::string& cause_uuid, std::int32_t evse_id) {
    return cause_uuid + "/faulted/" + std::to_string(evse_id);
}

// libocpp reports the latest error when it is asked for the status. That is the fault, not the report of its cause
ocpp::DateTime fault_timestamp() {
    return ocpp::DateTime();
}

template <typename T> std::string text_of(const std::optional<T>& value) {
    return value.has_value() ? value.value().get() : std::string();
}

bool reports_differ(const ocpp::v16::ErrorInfo& a, const ocpp::v16::ErrorInfo& b) {
    return a.error_code != b.error_code or text_of(a.info) != text_of(b.info) or
           text_of(a.vendor_id) != text_of(b.vendor_id) or text_of(a.vendor_error_code) != text_of(b.vendor_error_code);
}

template <typename State> std::optional<Error> held_cleared_error(const State& state, const std::string& uuid) {
    const auto held = std::find_if(state.held.begin(), state.held.end(), [&uuid](const auto& entry) {
        return entry.error.uuid.uuid == uuid and entry.cleared != nullptr;
    });
    return held != state.held.end() ? std::optional<Error>(held->error) : std::nullopt;
}

template <typename Faults> bool is_fault_on_any_evse(const Faults& faults, const std::string& cause_uuid) {
    return std::any_of(faults.begin(), faults.end(),
                       [&cause_uuid](const auto& entry) { return entry.second.count(cause_uuid) != 0; });
}

template <typename State>
std::optional<std::chrono::steady_clock::time_point> take_held_due(State& state, const std::string& uuid) {
    const auto held = std::find_if(state.held.begin(), state.held.end(),
                                   [&uuid](const auto& entry) { return entry.error.uuid.uuid == uuid; });
    if (held == state.held.end()) {
        return std::nullopt;
    }
    const auto due = held->due;
    state.held.erase(held);
    return due;
}

} // namespace

V16ErrorReporter::V16ErrorReporter(convert_t convert, convert_t convert_cause) :
    m_convert(std::move(convert)), m_convert_cause(std::move(convert_cause)) {
}

void V16ErrorReporter::raise(std::int32_t evse_id, const Error& error, const Mode& mode, const raised_t& raised,
                             const cleared_t& cleared) {
    auto state = m_state.handle();
    state->active.insert_or_assign(error.uuid.uuid, ActiveError{evse_id, error});
    if (state->suspended) {
        return;
    }

    if (is_inoperative(error)) {
        raise_inoperative(*state, evse_id, error, mode, nullptr, raised, cleared);
        return;
    }
    if (!mode.causes_as_faults) {
        report(*state, evse_id, error, raised);
        return;
    }

    // evse_manager/Inoperative can arrive before the error it names
    bool is_fault = false;
    for (const auto& [uuid, active] : state->active) {
        if (!is_inoperative(active.error) or !names(active.error, error)) {
            continue;
        }
        is_fault = true;
        report_cause_fault(*state, active.evse_id, error, raised);

        // the fault of its cause takes the place of evse_manager/Inoperative
        state->held.remove_if([&uuid = uuid](const HeldError& entry) { return entry.error.uuid.uuid == uuid; });
        auto& faults = state->faults[active.evse_id];
        const auto itself = faults.find(NO_CAUSE);
        if (itself != faults.end()) {
            cleared(active.evse_id, itself->second);
            faults.erase(itself);
        }
    }
    if (is_fault) {
        return;
    }

    if (mode.hold_time <= std::chrono::milliseconds::zero()) {
        report(*state, evse_id, error, raised);
        return;
    }
    hold(*state, {std::chrono::steady_clock::now() + mode.hold_time, evse_id, error, raised});
}

void V16ErrorReporter::update(std::int32_t evse_id, const Error& error, const Mode& mode, const raised_t& raised,
                              const raised_t& updated, const cleared_t& cleared) {
    auto state = m_state.handle();
    const auto& uuid = error.uuid.uuid;
    const auto active = state->active.find(uuid);
    const auto raised_on_evse_id = active != state->active.end() ? active->second.evse_id : evse_id;
    const auto previous =
        active != state->active.end() ? std::optional<Error>(active->second.error) : std::optional<Error>();
    state->active.insert_or_assign(uuid, ActiveError{raised_on_evse_id, error});
    if (state->suspended) {
        return;
    }

    if (is_inoperative(error)) {
        const bool fields_changed =
            previous.has_value() and reports_differ(m_convert(previous.value()), m_convert(error));
        raise_inoperative(*state, raised_on_evse_id, error, mode, fields_changed ? &updated : nullptr, raised, cleared);
        return;
    }
    // libocpp knows nothing of an error that was not raised
    if (previous.has_value()) {
        update_reports(*state, previous.value(), error, updated);
    }
}

void V16ErrorReporter::clear(std::int32_t evse_id, const Error& error, const Mode& mode, const raised_t& raised,
                             const cleared_t& cleared) {
    auto state = m_state.handle();
    const auto& uuid = error.uuid.uuid;
    const auto active = state->active.find(uuid);
    const auto raised_on_evse_id = active != state->active.end() ? active->second.evse_id : evse_id;
    state->active.erase(uuid);
    if (state->suspended) {
        return;
    }

    const auto held = std::find_if(state->held.begin(), state->held.end(),
                                   [&uuid](const HeldError& entry) { return entry.error.uuid.uuid == uuid; });
    if (held != state->held.end() and held->fault_ended) {
        state->held.erase(held);
        return;
    }
    if (held != state->held.end() and !is_inoperative(error)) {
        held->cleared = cleared;
        return;
    }
    if (held != state->held.end()) {
        // libocpp only knows how to clear an error it was told about
        held->raised(held->evse_id, m_convert(held->error));
        cleared(held->evse_id, uuid);
        state->held.erase(held);
        return;
    }

    if (is_inoperative(error)) {
        end_faults(*state, raised_on_evse_id, mode, raised, cleared);
        return;
    }

    const auto reported = state->reported.find(uuid);
    if (reported != state->reported.end()) {
        cleared(reported->second, uuid);
        state->reported.erase(reported);
        return;
    }

    // a cause that was only reported as a fault has no report to clear: its fault ends with evse_manager/Inoperative
    if (!is_fault_on_any_evse(state->faults, uuid)) {
        cleared(evse_id, uuid);
    }
}

void V16ErrorReporter::report_due(std::chrono::steady_clock::time_point now) {
    auto state = m_state.handle();
    while (!state->held.empty() and state->held.front().due <= now) {
        const auto entry = std::move(state->held.front());
        state->held.pop_front();
        if (is_inoperative(entry.error)) {
            report_inoperative_itself(*state, entry.evse_id, entry.error, entry.raised);
        } else if (entry.cleared != nullptr) {
            // libocpp only knows how to clear an error it was told about
            entry.raised(entry.evse_id, m_convert(entry.error));
            entry.cleared(entry.evse_id, entry.error.uuid.uuid);
        } else {
            report(*state, entry.evse_id, entry.error, entry.raised);
        }
    }
    arm_timer(*state);
}

void V16ErrorReporter::reset() {
    auto state = m_state.handle();
    forget_reports(*state);
    state->suspended = true;
}

void V16ErrorReporter::replay(const Mode& mode, const raised_t& raised) {
    auto state = m_state.handle();
    forget_reports(*state);
    state->suspended = false;

    std::vector<ActiveError> errors;
    for (const auto& [uuid, active] : state->active) {
        errors.push_back(active);
    }
    std::stable_sort(errors.begin(), errors.end(),
                     [](const ActiveError& a, const ActiveError& b) { return a.error.timestamp < b.error.timestamp; });

    // libocpp knows no fault that would have to be ended
    const cleared_t nothing_to_clear = [](std::int32_t, const std::string&) {};
    for (const auto& [evse_id, error] : errors) {
        if (is_inoperative(error)) {
            // libocpp describes a connector by its latest error once it is started. That is the fault, not an error
            // that was raised while evse_manager/Inoperative was already active.
            auto fault = error;
            fault.timestamp = Error::time_point::clock::now();
            raise_inoperative(*state, evse_id, fault, Mode{mode.causes_as_faults}, nullptr, raised, nothing_to_clear);
        }
    }
    for (const auto& [evse_id, error] : errors) {
        if (!is_inoperative(error) and !is_fault_on_any_evse(state->faults, error.uuid.uuid)) {
            report(*state, evse_id, error, raised);
        }
    }
}

void V16ErrorReporter::forget_reports(State& state) {
    m_timer.stop();
    state.held.clear();
    state.reported.clear();
    state.faults.clear();
}

void V16ErrorReporter::report(State& state, std::int32_t evse_id, const Error& error, const raised_t& raised) {
    raised(evse_id, m_convert(error));
    state.reported.insert_or_assign(error.uuid.uuid, evse_id);
}

void V16ErrorReporter::update_reports(State& state, const Error& previous, const Error& error,
                                      const raised_t& updated) {
    const auto& uuid = error.uuid.uuid;
    const auto held = std::find_if(state.held.begin(), state.held.end(), [&uuid](const HeldError& entry) {
        return entry.error.uuid.uuid == uuid and entry.cleared == nullptr;
    });
    if (held != state.held.end()) {
        held->error = error;
        return;
    }

    const auto reported = state.reported.find(uuid);
    if (reported != state.reported.end()) {
        const auto info = m_convert(error);
        if (reports_differ(m_convert(previous), info)) {
            updated(reported->second, info);
        }
    }

    for (const auto& [evse_id, faults] : state.faults) {
        const auto fault = faults.find(uuid);
        if (fault == faults.end()) {
            continue;
        }
        auto info = m_convert_cause(error);
        if (!reports_differ(m_convert_cause(previous), info)) {
            continue;
        }
        info.is_fault = true;
        info.uuid = fault->second;
        info.timestamp = fault_timestamp();
        updated(evse_id, info);
    }
}

void V16ErrorReporter::raise_inoperative(State& state, std::int32_t evse_id, const Error& inoperative, const Mode& mode,
                                         const raised_t* changed_fields, const raised_t& raised,
                                         const cleared_t& cleared) {
    auto& faults = state.faults[evse_id];
    const auto previous = std::exchange(faults, {});
    const auto& uuid = inoperative.uuid.uuid;
    // an update does not make evse_manager/Inoperative wait any longer for its causes
    const auto due = take_held_due(state, uuid).value_or(std::chrono::steady_clock::now() + mode.hold_time);

    if (mode.causes_as_faults) {
        for (const auto& cause_uuid : inoperative.caused_by) {
            const auto kept = previous.find(cause_uuid.uuid);
            const auto cause = state.active.find(cause_uuid.uuid);
            if (kept != previous.end()) {
                faults.insert(*kept);
            } else if (cause != state.active.end()) {
                report_cause_fault(state, evse_id, cause->second.error, raised);
            } else if (const auto cleared_cause = held_cleared_error(state, cause_uuid.uuid);
                       cleared_cause.has_value()) {
                report_cause_fault(state, evse_id, cleared_cause.value(), raised);
            }
        }
    }

    const auto itself = previous.find(NO_CAUSE);
    if (faults.empty() and itself != previous.end()) {
        faults.insert(*itself);
        if (changed_fields != nullptr) {
            auto info = m_convert(inoperative);
            info.timestamp = fault_timestamp();
            (*changed_fields)(evse_id, info);
        }
    }

    if (faults.empty()) {
        // an evse_manager/Inoperative that names no cause has nothing to wait for, and one whose faults all ended
        // must not leave the connector without a fault
        const bool is_held = mode.causes_as_faults and mode.hold_time > std::chrono::milliseconds::zero() and
                             !inoperative.caused_by.empty() and previous.empty();
        if (is_held) {
            hold(state, {due, evse_id, inoperative, raised});
        } else {
            report_inoperative_itself(state, evse_id, inoperative, raised);
        }
    }

    // after the faults that take over, so that the connector stays faulted
    for (const auto& [cause_uuid, previous_uuid] : previous) {
        const auto kept = faults.find(cause_uuid);
        if (kept != faults.end() and kept->second == previous_uuid) {
            continue;
        }
        cleared(evse_id, previous_uuid);
        report_after_its_fault(state, cause_uuid, mode, raised);
    }
}

void V16ErrorReporter::report_inoperative_itself(State& state, std::int32_t evse_id, const Error& inoperative,
                                                 const raised_t& raised) {
    raised(evse_id, m_convert(inoperative));
    state.faults[evse_id].insert_or_assign(NO_CAUSE, inoperative.uuid.uuid);
}

void V16ErrorReporter::report_cause_fault(State& state, std::int32_t evse_id, const Error& cause,
                                          const raised_t& raised) {
    const auto& uuid = cause.uuid.uuid;
    auto& faults = state.faults[evse_id];
    if (faults.count(uuid) != 0) {
        return;
    }
    // still held back, the cause is only reported as a fault
    state.held.remove_if([&uuid](const HeldError& entry) { return entry.error.uuid.uuid == uuid; });

    auto info = m_convert_cause(cause);
    info.is_fault = true;
    info.uuid = fault_uuid(uuid, evse_id);
    info.timestamp = fault_timestamp();
    raised(evse_id, info);
    faults.insert_or_assign(uuid, info.uuid);
}

void V16ErrorReporter::end_faults(State& state, std::int32_t evse_id, const Mode& mode, const raised_t& raised,
                                  const cleared_t& cleared) {
    const auto entry = state.faults.find(evse_id);
    if (entry == state.faults.end()) {
        return;
    }
    const auto faults = std::move(entry->second);
    state.faults.erase(entry);
    for (const auto& [cause_uuid, uuid] : faults) {
        cleared(evse_id, uuid);
    }

    for (const auto& [cause_uuid, uuid] : faults) {
        report_after_its_fault(state, cause_uuid, mode, raised);
    }
}

// A cause that is still active and was only reported as a fault is an error like any other from here on. Its clear
// can be on its way: it comes from another module than the evse_manager/Inoperative that no longer names it.
void V16ErrorReporter::report_after_its_fault(State& state, const std::string& cause_uuid, const Mode& mode,
                                              const raised_t& raised) {
    const auto cause = state.active.find(cause_uuid);
    if (cause == state.active.end() or state.reported.count(cause_uuid) != 0 or
        is_fault_on_any_evse(state.faults, cause_uuid)) {
        return;
    }
    const auto& [evse_id, error] = cause->second;
    if (mode.hold_time <= std::chrono::milliseconds::zero()) {
        report(state, evse_id, error, raised);
        return;
    }
    hold(state, {std::chrono::steady_clock::now() + mode.hold_time, evse_id, error, raised, {}, true});
}

void V16ErrorReporter::hold(State& state, HeldError entry) {
    const auto later = std::find_if(state.held.begin(), state.held.end(),
                                    [&entry](const HeldError& held) { return held.due > entry.due; });
    state.held.insert(later, std::move(entry));
    arm_timer(state);
}

void V16ErrorReporter::arm_timer(const State& state) {
    if (state.held.empty()) {
        return;
    }
    const auto delay = std::max(state.held.front().due - std::chrono::steady_clock::now(),
                                std::chrono::steady_clock::duration::zero());
    m_timer.timeout([this]() { report_due(std::chrono::steady_clock::now()); }, delay);
}

} // namespace ocpp_multi
