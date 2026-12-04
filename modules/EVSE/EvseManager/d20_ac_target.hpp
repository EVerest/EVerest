// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <functional>
#include <mutex>
#include <optional>
#include <utility>

#include <generated/types/iso15118.hpp>

namespace module {

/// Sends the max current, signed by direction (see Charger::set_max_current), as the target of the
/// selected ISO 15118-20 AC service. The last one is kept for an AC service selected after it, whose
/// first charge loop request may come before the next max current.
class D20AcTarget {
public:
    using Send = std::function<void(float ampere)>;

    explicit D20AcTarget(Send send) : send(std::move(send)) {
    }

    /// Keeps ampere and sends it if the selected service carries AC target values.
    void update(float ampere) {
        std::scoped_lock lock(mutex);
        last_ampere = ampere;
        if (service.has_value() and has_ac_target_values(service.value())) {
            send(ampere);
        }
    }

    /// Selects s and sends the last max current, if any, if s carries AC target values.
    void select(types::iso15118::ServiceCategory s) {
        std::scoped_lock lock(mutex);
        service = s;
        if (last_ampere.has_value() and has_ac_target_values(s)) {
            send(last_ampere.value());
        }
    }

    /// Forgets the selected service.
    void clear() {
        std::scoped_lock lock(mutex);
        service.reset();
    }

private:
    // The AC DER services carry the same AC target values as AC.
    static bool has_ac_target_values(types::iso15118::ServiceCategory s) {
        using types::iso15118::ServiceCategory;
        return s == ServiceCategory::AC or s == ServiceCategory::AC_BPT or s == ServiceCategory::AC_DER_IEC or
               s == ServiceCategory::AC_DER_SAE;
    }

    std::mutex mutex;
    Send send;
    std::optional<types::iso15118::ServiceCategory> service;
    std::optional<float> last_ampere;
};

} // namespace module
