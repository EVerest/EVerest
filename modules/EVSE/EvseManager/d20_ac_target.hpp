// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <exception>
#include <functional>
#include <mutex>
#include <optional>
#include <utility>

#include <everest/logging.hpp>
#include <generated/types/evse_board_support.hpp>
#include <generated/types/iso15118.hpp>
#include <generated/types/units.hpp>

namespace module {

/// The AC target power for a max current signed by direction (see Charger::set_max_current): an export
/// target scales by the export phase count.
inline float ac_target_power_W(float ampere, const types::evse_board_support::HardwareCapabilities& caps,
                               double nominal_voltage) {
    const auto phase_count = ampere < 0.0f ? caps.max_phase_count_export : caps.max_phase_count_import;
    return ampere * static_cast<float>(nominal_voltage) * static_cast<float>(phase_count);
}

/// Wraps a send so that a std::exception, such as a command timeout, is logged and swallowed. It then cannot
/// escape into the caller (a variable callback worker, the Charger thread) or strand the target pending
/// behind the failed one.
inline std::function<void(float)> logging_send_errors(std::function<void(float)> send) {
    return [send = std::move(send)](float ampere) {
        try {
            send(ampere);
        } catch (const std::exception& e) {
            EVLOG_error << "Sending the ISO 15118-20 AC target " << ampere << " A failed: " << e.what();
        }
    };
}

/// Sends the max current, signed by direction, as the target of the selected ISO 15118-20 AC service. The
/// last one is kept for an AC service selected after it, whose first charge loop request may come before
/// the next max current. A negative one is sent only to a service with export.
///
/// The send may block on a command reply, so it runs outside the state mutex, one sender at a time. Only the
/// latest target waits behind a send in progress: a newer one replaces it. clear() drops it.
class D20AcTarget {
public:
    using Send = std::function<void(float ampere)>;

    explicit D20AcTarget(Send send) : send(std::move(send)) {
    }

    /// Returns the selected service as of this update.
    std::optional<types::iso15118::ServiceCategory> update(float ampere) {
        std::unique_lock lock(mutex);
        last_ampere = ampere;
        const auto snapshot = service;
        if (snapshot.has_value() and accepts(snapshot.value(), ampere)) {
            pending = ampere;
            drain(lock);
        } else {
            pending.reset();
        }
        return snapshot;
    }

    void select(types::iso15118::ServiceCategory s) {
        std::unique_lock lock(mutex);
        service = s;
        pending.reset();
        if (last_ampere.has_value() and accepts(s, last_ampere.value())) {
            pending = last_ampere;
            drain(lock);
        }
    }

    void clear() {
        std::scoped_lock lock(mutex);
        service.reset();
        pending.reset();
    }

    std::optional<types::iso15118::ServiceCategory> selected() {
        std::scoped_lock lock(mutex);
        return service;
    }

private:
    static bool has_ac_target_values(types::iso15118::ServiceCategory s) {
        using types::iso15118::ServiceCategory;
        return s == ServiceCategory::AC or s == ServiceCategory::AC_BPT or s == ServiceCategory::AC_DER_IEC or
               s == ServiceCategory::AC_DER_SAE;
    }

    static bool has_export(types::iso15118::ServiceCategory s) {
        using types::iso15118::ServiceCategory;
        return s == ServiceCategory::AC_BPT or s == ServiceCategory::AC_DER_IEC or s == ServiceCategory::AC_DER_SAE;
    }

    static bool accepts(types::iso15118::ServiceCategory s, float ampere) {
        return has_ac_target_values(s) and (ampere >= 0.0f or has_export(s));
    }

    // The thread that finds no sender running becomes it and sends until no target is pending.
    void drain(std::unique_lock<std::mutex>& lock) {
        if (sending) {
            return;
        }
        sending = true;
        std::exception_ptr error;
        while (pending.has_value()) {
            const auto ampere = pending.value();
            pending.reset();
            lock.unlock();
            try {
                send(ampere);
            } catch (...) {
                error = std::current_exception();
            }
            lock.lock();
        }
        sending = false;
        if (error) {
            std::rethrow_exception(error);
        }
    }

    std::mutex mutex;
    Send send;
    std::optional<types::iso15118::ServiceCategory> service;
    std::optional<float> last_ampere;
    std::optional<float> pending;
    bool sending{false};
};

} // namespace module
