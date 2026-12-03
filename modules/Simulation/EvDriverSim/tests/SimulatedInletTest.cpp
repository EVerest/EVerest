// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "../main/SimulatedInlet.hpp"
#include <catch2/catch_test_macros.hpp>

using module::SimulatedInlet;
using Raw = types::connector_lock::LockState;
using namespace std::chrono_literals;

namespace {
std::optional<Raw> poll(SimulatedInlet& inlet, SimulatedInlet::Clock::time_point now = SimulatedInlet::Clock::now()) {
    std::optional<Raw> result;
    inlet.publish_due([&](Raw raw) { result = raw; }, now);
    return result;
}
} // namespace

TEST_CASE("Driver publishes delayed mechanical state and confirms repeated lock commands", "[evdriver][inlet]") {
    SimulatedInlet inlet(10ms);
    SimulatedInlet::Clock::time_point start{};
    inlet.start(start);
    CHECK_FALSE(inlet.removable());
    CHECK_FALSE(poll(inlet, start + 9ms));
    CHECK(poll(inlet, start + 10ms) == Raw::Unlocked);
    CHECK(inlet.removable());
    for (auto when : {start + 11ms, start + 30ms}) {
        inlet.actuate(true, when);
        CHECK(inlet.locked());
        CHECK_FALSE(inlet.removable());
        CHECK_FALSE(poll(inlet, when));
        CHECK(poll(inlet, when + 10ms) == Raw::Locked);
    }
}

TEST_CASE("Driver cancels obsolete feedback on unlock or forced removal", "[evdriver][inlet]") {
    SimulatedInlet inlet(20ms);
    SimulatedInlet::Clock::time_point now{};
    inlet.actuate(true, now);
    SECTION("unlock supersedes lock") {
        inlet.actuate(false, now + 5ms);
        CHECK_FALSE(poll(inlet, now + 20ms));
        CHECK_FALSE(inlet.removable());
        CHECK(poll(inlet, now + 25ms) == Raw::Unlocked);
        CHECK(inlet.removable());
    }
    SECTION("forced removal sends no unlock confirmation") {
        inlet.removed();
        CHECK_FALSE(inlet.locked());
        CHECK_FALSE(poll(inlet, now + 1s));
        CHECK_FALSE(inlet.last_feedback());
    }
    SECTION("disabled feedback keeps release unconfirmed") {
        SimulatedInlet silent(0ms);
        silent.feedback(false, now);
        silent.actuate(true, now);
        CHECK(silent.locked());
        silent.actuate(false, now);
        CHECK_FALSE(poll(silent, now + 1s));
        CHECK_FALSE(silent.removable());
    }
}

TEST_CASE("Repeated lock requests preserve the first confirmation deadline", "[evdriver][inlet]") {
    SimulatedInlet inlet(10ms);
    SimulatedInlet::Clock::time_point now{};
    inlet.actuate(true, now);
    inlet.actuate(true, now + 5ms);
    CHECK(poll(inlet, now + 10ms) == Raw::Locked);
    CHECK(poll(inlet, now + 15ms) == Raw::Locked);
}

TEST_CASE("Failed motion suppresses stale confirmation until a successful retry", "[evdriver][inlet]") {
    SimulatedInlet inlet(10ms);
    SimulatedInlet::Clock::time_point start{};
    inlet.actuate(false, start);
    inlet.failed();
    CHECK_FALSE(inlet.locked());
    CHECK_FALSE(poll(inlet, start + 10ms));
    CHECK_FALSE(inlet.removable());
    inlet.actuate(false, start + 11ms);
    CHECK(poll(inlet, start + 21ms) == Raw::Unlocked);
    CHECK(inlet.removable());
}

TEST_CASE("Failed feedback preserves the last publication and blocks removal", "[evdriver][inlet]") {
    SimulatedInlet inlet(0ms);
    inlet.actuate(true);
    REQUIRE(poll(inlet) == Raw::Locked);
    inlet.actuate(false);
    REQUIRE_THROWS(inlet.publish_due([](Raw) { throw std::runtime_error("unavailable"); }));
    CHECK(inlet.last_feedback() == Raw::Locked);
    CHECK_FALSE(inlet.removable());
    CHECK_FALSE(inlet.deadline());
}

TEST_CASE("Driver reports no feedback while feedback is withheld", "[evdriver][inlet]") {
    SimulatedInlet inlet(0ms);
    SimulatedInlet::Clock::time_point now{};
    inlet.start(now);
    REQUIRE(poll(inlet, now) == Raw::Unlocked);
    inlet.feedback(false, now);
    inlet.actuate(true, now);
    CHECK_FALSE(poll(inlet, now + 1s));
    CHECK_FALSE(inlet.last_feedback());
    inlet.feedback(true, now + 1s);
    CHECK(poll(inlet, now + 1s) == Raw::Locked);
    CHECK(inlet.last_feedback() == Raw::Locked);
}
