// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#ifndef TIMEOUT_HPP
#define TIMEOUT_HPP

#include <chrono>
#include <condition_variable>
#include <sigslot/signal.hpp>

#include "utils/thread.hpp"

using namespace std::chrono;

/*
 Simple helper class for a polling timeout
*/

class Timeout {
public:
    void start(milliseconds _t) {
        t = _t;
        start_time = steady_clock::now();
        running = true;
    }

    void stop() {
        running = false;
    }

    bool is_running() {
        return running;
    }

    bool reached() {
        if (!running)
            return false;
        if ((steady_clock::now() - start_time) > t) {
            running = false;
            return true;
        } else {
            return false;
        }
    }

private:
    milliseconds t;
    time_point<steady_clock> start_time;
    bool running{false};
};

/* Simple helper class for a timeout with internal thread */
class AsyncTimeout {
public:
    ~AsyncTimeout() {
        stop();
    }

    void start(milliseconds _t) {
        std::scoped_lock lock(mutex);

        if (running) {
            stop_wait_thread();
            running = false;
        }

        t = _t;
        start_time = steady_clock::now();
        cancelled = false;

        // start waiting thread
        wait_thread = std::thread([this, deadline = start_time + t]() {
            std::unique_lock wait_lock(wait_mutex);
            if (not wait_cv.wait_until(wait_lock, deadline, [this]() { return cancelled; })) {
                wait_lock.unlock();
                // The timer is still running in the callbacks, so they can also call reached() and
                // get a true as return value.
                signal_reached();
            }
        });
        running = true;
    }

    void stop() {
        std::scoped_lock lock(mutex);
        if (running) {
            stop_wait_thread();
            running = false;
        }
    }

    bool is_running() {
        std::scoped_lock lock(mutex);
        return running;
    }

    bool reached() {
        std::scoped_lock lock(mutex);
        return reached_nolock();
    }

    sigslot::signal<> signal_reached;

private:
    void stop_wait_thread() {
        {
            std::scoped_lock wait_lock(wait_mutex);
            cancelled = true;
        }
        wait_cv.notify_all();
        wait_thread.stop();
    }

    bool reached_nolock() {
        if (!running) {
            return false;
        } else if ((steady_clock::now() - start_time) >= t) {
            return true;
        } else {
            return false;
        }
    }

    milliseconds t;
    time_point<steady_clock> start_time;
    bool running{false};
    std::mutex mutex;
    std::mutex wait_mutex;
    std::condition_variable wait_cv;
    bool cancelled{false};
    Everest::Thread wait_thread;
};

#endif
