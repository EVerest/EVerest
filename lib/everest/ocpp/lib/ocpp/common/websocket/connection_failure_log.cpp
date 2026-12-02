// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <ocpp/common/websocket/connection_failure_log.hpp>

namespace ocpp {

ConnectionFailureLog::ConnectionFailureLog(clock::duration reminder_interval) : m_reminder_interval(reminder_interval) {
}

ConnectionFailureLog::Decision ConnectionFailureLog::on_failure(const std::string& failure, clock::time_point now) {
    ++m_failures_since_success;

    const bool repeated = m_last_failure == failure;
    if (repeated and now - m_last_reported < m_reminder_interval) {
        ++m_unreported_repeats;
        return {false, m_unreported_repeats};
    }

    const auto unreported_repeats = repeated ? m_unreported_repeats : 0;
    m_last_failure = failure;
    m_last_reported = now;
    m_unreported_repeats = 0;
    return {true, unreported_repeats};
}

std::uint32_t ConnectionFailureLog::on_success() {
    const auto failures = m_failures_since_success;
    m_last_failure.reset();
    m_unreported_repeats = 0;
    m_failures_since_success = 0;
    return failures;
}

bool ConnectionFailureLog::is_failing() const {
    return m_failures_since_success > 0;
}

} // namespace ocpp
