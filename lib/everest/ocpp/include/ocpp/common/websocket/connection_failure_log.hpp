// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace ocpp {

/// \brief Decides which failed connection attempts are logged as errors. A failure that repeats on every reconnect
/// attempt is reported the first time and then once per reminder interval, a different failure is reported at once.
class ConnectionFailureLog {
public:
    using clock = std::chrono::steady_clock;

    struct Decision {
        /// \brief Whether to log the failure as an error, otherwise as debug
        bool report;
        /// \brief How often the same failure occurred without being reported since it was last reported
        std::uint32_t unreported_repeats;
    };

    explicit ConnectionFailureLog(clock::duration reminder_interval);

    /// \brief Records a failed connection attempt with its \p failure description
    Decision on_failure(const std::string& failure, clock::time_point now);

    /// \brief Records a successful connection, after which any failure is reported again
    /// \return The number of failed attempts since the previous successful connection
    std::uint32_t on_success();

    /// \brief Whether connection attempts failed since the last successful connection
    bool is_failing() const;

private:
    clock::duration m_reminder_interval;
    std::optional<std::string> m_last_failure;
    clock::time_point m_last_reported;
    std::uint32_t m_unreported_repeats{0};
    std::uint32_t m_failures_since_success{0};
};

} // namespace ocpp
