// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <thread>

#include <gtest/gtest.h>

namespace libtimer {

/// Aborts the process when a test takes longer than \p limit: a deadlocked test cannot be failed otherwise, and the
/// core dump shows where its threads wait.
class Watchdog {
public:
    explicit Watchdog(std::chrono::seconds limit) :
        m_thread([this, limit] {
            std::unique_lock<std::mutex> lock(m_mutex);
            if (not m_finished_changed.wait_for(lock, limit, [this] { return m_finished; })) {
                const auto* test = ::testing::UnitTest::GetInstance()->current_test_info();
                std::cerr << "Deadlock: " << (test != nullptr ? test->name() : "test") << " did not finish within "
                          << limit.count() << " s" << std::endl;
                std::abort();
            }
        }) {
    }
    Watchdog(const Watchdog&) = delete;
    Watchdog& operator=(const Watchdog&) = delete;
    Watchdog(Watchdog&&) = delete;
    Watchdog& operator=(Watchdog&&) = delete;
    ~Watchdog() {
        {
            const std::lock_guard<std::mutex> lock(m_mutex);
            m_finished = true;
        }
        m_finished_changed.notify_all();
        m_thread.join();
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_finished_changed;
    bool m_finished{false};
    std::thread m_thread;
};

} // namespace libtimer
