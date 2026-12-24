// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// Exercise disarm and flush with both pending and empty nonblocking timerfds.

#include <catch2/catch_test_macros.hpp>
#include <everest/io/event/event_fd.hpp>
#include <everest/io/event/fd_event_handler.hpp>
#include <everest/io/event/timer_fd.hpp>

#include <cerrno>
#include <chrono>
#include <thread>

using everest::lib::io::event::event_fd;
using everest::lib::io::event::fd_event_handler;
using everest::lib::io::event::timer_fd;

namespace {

void wait_for_fire(timer_fd& fd, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        // poll-by-read would consume; we just spin until the deadline.
        // Callers verify with a read() afterward.
        (void)fd;
    }
}

} // namespace

TEST_CASE("timer_fd reports a pending fire after the timeout elapses", "[evctl][timer_fd]") {
    timer_fd fd;
    REQUIRE(fd.valid());

    REQUIRE(fd.set_timeout_ms(1));
    wait_for_fire(fd, std::chrono::milliseconds(20));

    const int n = fd.read();
    REQUIRE(n > 0);
}

TEST_CASE("timer_fd read after disarm returns EAGAIN when nothing is pending", "[evctl][timer_fd]") {
    timer_fd fd;
    REQUIRE(fd.valid());

    errno = 0;
    REQUIRE(fd.read() < 0);
    REQUIRE(errno == EAGAIN);
}

TEST_CASE("disarm-then-read consumes a stale pending fire", "[evctl][timer_fd]") {
    timer_fd fd;
    REQUIRE(fd.valid());

    REQUIRE(fd.set_timeout_ms(1));
    wait_for_fire(fd, std::chrono::milliseconds(20));

    REQUIRE(fd.set_timeout_ms(0));
    errno = 0;
    const int flushed = fd.read();
    // The flush may either return the pending count (>0) or, if the kernel
    // already absorbed the canceled fire, EAGAIN. Either outcome means the
    // fd is now empty.
    if (flushed < 0) {
        REQUIRE(errno == EAGAIN);
    }

    errno = 0;
    REQUIRE(fd.read() < 0);
    REQUIRE(errno == EAGAIN);
}

TEST_CASE("fd_event_handler rejects duplicate registration of the same fd", "[evctl][fd_event_handler]") {
    // The runtime relies on a failed epoll registration being reported at startup.
    fd_event_handler loop;
    event_fd ev;
    REQUIRE(ev.valid());

    REQUIRE(loop.register_event_handler(&ev, [](auto&&) {}));
    REQUIRE_FALSE(loop.register_event_handler(&ev, [](auto&&) {}));
}
