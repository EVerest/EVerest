// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "../main/InletLock.hpp"
#include "../main/BehaviorRegistry.hpp"
#include <catch2/catch_test_macros.hpp>

using module::InletLock;
using namespace std::chrono_literals;

TEST_CASE("Missing inlet provider confirms the power gate at startup", "[inlet]") {
    InletLock lock;
    CHECK(lock.power_permitted());
}

namespace {
using State = InletLock::State;
using Policy = InletLock::Policy;
using Hook = InletLock::Hook;
using Raw = types::connector_lock::LockState;
using Command = InletLock::Command;
using Confirmation = InletLock::Confirmation;
struct Fixture {
    InletLock::Clock::time_point now{};
    std::vector<Command> commands;
    InletLock lock{100ms, [this](Command cmd) { commands.push_back(cmd); }};
};
} // namespace
TEST_CASE("Inlet lock samples the policy at plug and before power", "[inlet]") {
    Fixture f;
    CHECK(f.lock.state() == State::Unknown);
    f.lock.feedback(Raw::Unlocked, f.now);
    CHECK(f.lock.state() == State::Unlocked);
    module::BehaviorSet behaviors;
    const auto decide = [&](Hook hook) {
        f.lock.decide(hook, module::sample_behavior<module::BehaviorHook::InletLockDecision>(behaviors), f.now);
    };
    SECTION("lock on plug") {
        decide(Hook::Plug);
    }
    SECTION("defer locking") {
        behaviors.inlet_lock = Policy::LockBeforePower;
        decide(Hook::Plug);
        CHECK(f.commands.empty());
        CHECK_FALSE(f.lock.power_permitted());
        decide(Hook::BeforePower);
    }
    CHECK(f.commands == std::vector{Command::Lock});
    CHECK(f.lock.state() == State::Locking);
    CHECK_FALSE(f.lock.power_permitted());
    f.lock.feedback(Raw::Locked, f.now + 99ms);
    CHECK(f.lock.power_permitted());
    CHECK(f.lock.confirmation() == Confirmation::Feedback);
}

TEST_CASE("Lock feedback and repeated pilot observations cannot extend the command deadline", "[inlet]") {
    Fixture f;
    f.lock.decide(Hook::Plug, Policy::LockOnPlug, f.now);
    f.lock.feedback(Raw::Unknown, f.now + 80ms);
    f.lock.decide(Hook::BeforePower, Policy::LockOnPlug, f.now + 95ms);
    f.lock.feedback(Raw::Unlocked, f.now + 99ms);
    REQUIRE(f.lock.state() == State::Locking);
    SECTION("timer") {
        f.lock.expire(f.now + 100ms);
    }
    SECTION("feedback at the deadline") {
        f.lock.feedback(Raw::Locked, f.now + 100ms);
    }
    CHECK_FALSE(f.lock.power_permitted());
    CHECK(f.lock.state() == State::LockFailed);
    CHECK(f.commands.size() == 1);
}

TEST_CASE("Wake retains confirmed locking and a final actuator error revokes even a trusted gate", "[inlet]") {
    Fixture f;
    SECTION("startup feedback survives other observations") {
        f.lock.feedback(Raw::Locked, f.now);
        f.lock.feedback(Raw::Unknown, f.now);
        f.lock.decide(Hook::Plug, Policy::LockOnPlug, f.now);
        CHECK(f.lock.confirmation() == Confirmation::Feedback);
        f.lock.decide(Hook::Wake, Policy::LockOnPlug, f.now + 200ms);
        CHECK(f.commands == std::vector{Command::Lock});
    }
    SECTION("command trust") {
        f.lock = InletLock(0ms, [&](Command cmd) { f.commands.push_back(cmd); });
        f.lock.decide(Hook::Plug, Policy::LockOnPlug, f.now);
        CHECK(f.lock.confirmation() == Confirmation::TrustedCommand);
    }
    CHECK(f.lock.power_permitted());
    f.lock.failed(Command::Lock);
    CHECK(f.lock.state() == State::LockFailed);
    CHECK_FALSE(f.lock.power_permitted());
}

TEST_CASE("Safe electrical release requires fresh unlock feedback", "[inlet]") {
    Fixture f;
    f.lock.decide(Hook::Plug, Policy::LockOnPlug, f.now);
    f.lock.feedback(Raw::Locked, f.now);
    SECTION("AC current stopped, CP B and power off") {
        f.lock.release(InletLock::AcRelease{false, true, true}, f.now);
        f.lock.release(InletLock::AcRelease{true, false, true}, f.now);
        f.lock.release(InletLock::AcRelease{true, true, false}, f.now);
        CHECK(f.commands.size() == 1);
        f.lock.release(InletLock::AcRelease{true, true, true}, f.now);
    }
    SECTION("DC response and measured voltage or proof no session started") {
        using Session = InletLock::DcSession;
        for (auto volts : {std::optional<double>{}, std::optional{60.0}, std::optional{-90.0},
                           std::optional{std::numeric_limits<double>::quiet_NaN()}}) {
            f.lock.release(InletLock::DcRelease{Session::StopAcknowledged, volts, true}, f.now);
        }
        f.lock.release(InletLock::DcRelease{Session::Started, 0.0, true}, f.now);
        f.lock.release(InletLock::DcRelease{Session::NotStarted, 0.0, false}, f.now);
        CHECK(f.commands.size() == 1);
        auto session = Session::NotStarted;
        SECTION("SessionStopRes received") {
            session = Session::StopAcknowledged;
        }
        SECTION("NoCommonMode before session establishment") {
        }
        f.lock.release(InletLock::DcRelease{session, 59.9, true}, f.now);
    }
    CHECK(f.commands == std::vector{Command::Lock, Command::Unlock});
    CHECK_FALSE(f.lock.power_permitted());
    CHECK(f.lock.state() == State::Unlocking);
    CHECK(f.lock.raw() == Raw::Unknown);
    f.lock.feedback(Raw::Locked, f.now);
    f.lock.feedback(Raw::Unknown, f.now);
    CHECK(f.lock.state() == State::Unlocking);
    f.lock.feedback(Raw::Unlocked, f.now);
    CHECK(f.lock.state() == State::Unlocked);
    f.lock.decide(Hook::BeforePower, Policy::LockBeforePower, f.now);
    CHECK(f.lock.state() == State::Locking);
    CHECK(f.lock.confirmation() == Confirmation::Pending);
}

TEST_CASE("Policy bypass preserves a physical latch and a failed release blocks wake until a safe retry", "[inlet]") {
    Fixture f;
    f.lock.decide(Hook::Plug, Policy::None, f.now);
    CHECK(f.commands.empty());
    CHECK(f.lock.power_permitted());
    CHECK(f.lock.confirmation() == Confirmation::Bypassed);
    f.lock.release(InletLock::AcRelease{true, true, true}, f.now);
    CHECK(f.commands.empty());
    f.lock.decide(Hook::BeforePower, Policy::LockBeforePower, f.now);
    REQUIRE(f.lock.state() == State::Locking);
    f.lock.feedback(Raw::Locked, f.now);
    f.lock.decide(Hook::Wake, Policy::None, f.now);
    CHECK(f.commands.size() == 1);
    f.lock.release(InletLock::AcRelease{true, true, true}, f.now);
    f.lock.failed(Command::Unlock);
    CHECK(f.lock.state() == State::UnlockFailed);
    f.lock.decide(Hook::Wake, Policy::None, f.now);
    f.lock.feedback(Raw::Unlocked, f.now);
    f.lock.release(InletLock::AcRelease{true, true, true}, f.now);
    CHECK(f.commands.size() == 2);
    CHECK_FALSE(f.lock.power_permitted());
    f.lock.cleared(Command::Unlock);
    f.lock.release(InletLock::AcRelease{true, false, true}, f.now);
    CHECK(f.commands.size() == 2);
    f.lock.release(InletLock::AcRelease{true, true, true}, f.now);
    CHECK(f.commands.size() == 3);
    REQUIRE(f.lock.state() == State::Unlocking);
    f.lock.feedback(Raw::Unlocked, f.now);
    CHECK(f.lock.state() == State::Unlocked);
}

TEST_CASE("Early DC lock retry is limited to one per physical plug", "[inlet]") {
    Fixture f;
    f.lock.decide(Hook::Plug, Policy::LockOnPlug, f.now);
    f.lock.failed(Command::Lock);
    f.lock.retry_early_dc(false, f.now);
    CHECK(f.commands.size() == 1);
    f.lock.retry_early_dc(true, f.now + 50ms);
    REQUIRE(f.commands.size() == 2);
    CHECK(f.lock.deadline() == f.now + 150ms);
    f.lock.failed(Command::Lock);
    f.lock.retry_early_dc(true, f.now);
    CHECK(f.commands.size() == 2);
    CHECK(f.lock.state() == State::LockFailed);
    f.lock.release(InletLock::DcRelease{InletLock::DcSession::NotStarted, 48, true}, f.now);
    CHECK(f.lock.state() == State::Unlocking);
    f.lock.disconnected(f.now);
    CHECK(f.lock.state() == State::Unlocking);
    f.lock.feedback(Raw::Unlocked, f.now);
    CHECK(f.lock.state() == State::Unlocked);
    f.lock.decide(Hook::BeforePower, Policy::LockBeforePower, f.now);
    f.lock.failed(Command::Lock);
    f.lock.retry_early_dc(true, f.now);
    CHECK(f.lock.state() == State::LockFailed);
}

TEST_CASE("Command transport failure reports the available lock diagnostic", "[inlet]") {
    InletLock lock(0ms, [](Command) { throw std::runtime_error("disconnected"); });
    lock.decide(Hook::Plug, Policy::LockOnPlug);
    REQUIRE(lock.state() == State::LockFailed);
    CHECK(lock.reason() == "inlet_lock_failed");
    using Wire = InletLock::Wire;
    CHECK_FALSE(lock.wire_fault(Wire::Closed));
    CHECK_FALSE(lock.wire_fault(Wire::LegacyAc));
    REQUIRE(lock.wire_fault(Wire::LegacyDc));
    CHECK(lock.wire_fault(Wire::LegacyDc)->code == "FAILED_ChargerConnectorLockFault");
    REQUIRE(lock.wire_fault(Wire::Iso20));
    CHECK(lock.wire_fault(Wire::Iso20)->code ==
          "urn:iso:std:iso:15118:-20:EVTerminationCode:ChargerConnectorLockFault");
    CHECK(lock.wire_fault(Wire::Iso20)->explanation == "FAILED_ChargerConnectorLockFault");
    lock.release(InletLock::AcRelease{true, true, true});
    REQUIRE(lock.state() == State::UnlockFailed);
    CHECK(lock.reason() == "inlet_unlock_failed");
}

TEST_CASE("Inlet reports distinguish raw feedback, logical confirmation and failures", "[inlet]") {
    InletLock bypass;
    CHECK(bypass.report() ==
          nlohmann::json{
              {"state", "Locked"}, {"confirmation", "bypassed"}, {"lock_state", "Unknown"}, {"bypassed", true}});
    Fixture f;
    f.lock.decide(Hook::Plug, Policy::LockOnPlug, f.now);
    f.lock.expire(f.now + 100ms);
    CHECK(f.lock.report() == nlohmann::json{{"state", "LockFailed"},
                                            {"confirmation", "pending"},
                                            {"lock_state", "Unknown"},
                                            {"bypassed", false},
                                            {"reason", "inlet_lock_failed"}});
}

TEST_CASE("Before-power or wake closes the early DC retry window", "[inlet]") {
    Fixture f;
    f.lock.decide(Hook::Plug, Policy::LockOnPlug, f.now);
    f.lock.feedback(Raw::Locked, f.now);
    f.lock.decide(Hook::BeforePower, Policy::LockOnPlug, f.now);
    f.lock.failed(Command::Lock);
    f.lock.retry_early_dc(true, f.now);
    CHECK(f.lock.state() == State::LockFailed);
    CHECK(f.commands.size() == 1);
}

TEST_CASE("Re-enabling actuation after a bypass issues a lock even with retained feedback", "[inlet]") {
    Fixture f;
    f.lock.decide(Hook::Plug, Policy::LockOnPlug, f.now);
    f.lock.feedback(Raw::Locked, f.now);
    f.lock.decide(Hook::Wake, Policy::None, f.now);
    f.lock.decide(Hook::BeforePower, Policy::LockBeforePower, f.now);
    CHECK(f.commands == std::vector{Command::Lock, Command::Lock});
    CHECK(f.lock.confirmation() == Confirmation::Feedback);
}

TEST_CASE("Trust without feedback can start but cannot confirm release", "[inlet]") {
    InletLock lock(0ms, [](Command) {});
    lock.decide(Hook::Plug, Policy::LockOnPlug);
    CHECK(lock.raw() == Raw::Unknown);
    REQUIRE(lock.power_permitted());
    lock.release(InletLock::AcRelease{true, true, true});
    lock.expire(InletLock::Clock::now() + 1h);
    CHECK(lock.state() == State::Unlocking);
    CHECK_FALSE(lock.power_permitted());
    lock.feedback(Raw::Unlocked);
    CHECK(lock.state() == State::Unlocked);
}

TEST_CASE("A disconnect unlocks a commanded or reported lock and follows the feedback", "[inlet]") {
    Fixture f;
    f.lock.decide(Hook::Plug, Policy::LockOnPlug, f.now);
    SECTION("while moving") {
    }
    SECTION("while locked") {
        f.lock.feedback(Raw::Locked, f.now);
    }
    f.lock.disconnected(f.now + 10ms);
    CHECK_FALSE(f.lock.deadline());
    CHECK_FALSE(f.lock.power_permitted());
    CHECK(f.commands == std::vector{Command::Lock, Command::Unlock});
    CHECK(f.lock.state() == State::Unlocking);
    f.lock.feedback(Raw::Unlocked, f.now + 20ms);
    CHECK(f.lock.state() == State::Unlocked);
    f.lock.decide(Hook::Plug, Policy::LockOnPlug, f.now + 1s);
    CHECK(f.lock.state() == State::Locking);
}

TEST_CASE("A disconnect with no lock owed leaves the inlet unlocked", "[inlet]") {
    Fixture f;
    f.lock.feedback(Raw::Unlocked, f.now);
    f.lock.disconnected(f.now);
    CHECK(f.lock.state() == State::Unlocked);
    CHECK(f.commands.empty());
}

TEST_CASE("A plug while the disconnect unlock is in flight locks again", "[inlet]") {
    Fixture f;
    f.lock.decide(Hook::Plug, Policy::LockOnPlug, f.now);
    f.lock.feedback(Raw::Locked, f.now);
    f.lock.disconnected(f.now + 10ms);
    f.lock.decide(Hook::Plug, Policy::LockBeforePower, f.now + 20ms);
    CHECK(f.lock.state() == State::Unlocking);
    f.lock.decide(Hook::BeforePower, Policy::LockBeforePower, f.now + 30ms);
    CHECK(f.commands == std::vector{Command::Lock, Command::Unlock, Command::Lock});
    f.lock.feedback(Raw::Unlocked, f.now + 40ms);
    CHECK(f.lock.state() == State::Locking);
    f.lock.feedback(Raw::Locked, f.now + 50ms);
    CHECK(f.lock.power_permitted());
}

TEST_CASE("A forced unlock with an actuator sends Unlock unless one is in flight", "[inlet]") {
    Fixture f;
    SECTION("unlocked") {
        f.lock.feedback(Raw::Unlocked, f.now);
    }
    SECTION("bypassed") {
        f.lock.decide(Hook::Plug, Policy::None, f.now);
    }
    f.lock.force_unlock(f.now);
    CHECK(f.commands == std::vector{Command::Unlock});
    CHECK(f.lock.state() == State::Unlocking);
    f.lock.force_unlock(f.now);
    CHECK(f.commands.size() == 1);
}

TEST_CASE("An Unlocked report without an unlock request revokes a reported lock", "[inlet]") {
    Fixture f;
    SECTION("while locked") {
        f.lock.decide(Hook::Plug, Policy::LockOnPlug, f.now);
        f.lock.feedback(Raw::Locked, f.now);
        REQUIRE(f.lock.power_permitted());
        f.lock.feedback(Raw::Unlocked, f.now);
        CHECK(f.lock.state() == State::LockFailed);
        CHECK(f.lock.reason() == "inlet_lock_failed");
        CHECK_FALSE(f.lock.power_permitted());
        CHECK(f.commands == std::vector{Command::Lock});
    }
    SECTION("before a lock decision") {
        f.lock.feedback(Raw::Locked, f.now);
        f.lock.feedback(Raw::Unlocked, f.now);
        f.lock.decide(Hook::Plug, Policy::LockOnPlug, f.now);
        CHECK(f.lock.state() == State::Locking);
    }
    SECTION("while bypassed") {
        f.lock.decide(Hook::Plug, Policy::None, f.now);
        f.lock.feedback(Raw::Locked, f.now);
        f.lock.feedback(Raw::Unlocked, f.now);
        CHECK(f.lock.power_permitted());
    }
}

TEST_CASE("A queued Unlocked observation from before unlock cannot confirm removal", "[inlet]") {
    Fixture f;
    f.lock.decide(Hook::Plug, Policy::LockOnPlug, f.now);
    f.lock.feedback(Raw::Locked, f.now + 10ms);
    f.lock.release(InletLock::AcRelease{true, true, true}, f.now + 20ms);
    f.lock.feedback(Raw::Unlocked, f.now + 19ms);
    CHECK(f.lock.state() == State::Unlocking);
    CHECK(f.lock.raw() == Raw::Unknown);
    f.lock.feedback(Raw::Unlocked, f.now + 21ms);
    CHECK(f.lock.state() == State::Unlocked);
}

TEST_CASE("A pause, standby, restart or basic fallback retains the lock through electrical shutdown", "[inlet]") {
    using Next = InletLock::AfterStop;
    for (const auto next : {Next::Pause, Next::Standby, Next::ChargerRestart, Next::BasicFallback}) {
        Fixture f;
        f.lock.decide(Hook::Plug, Policy::LockOnPlug, f.now);
        f.lock.feedback(Raw::Locked, f.now);
        f.lock.release(InletLock::AcRelease{true, true, true, next}, f.now);
        f.lock.release(InletLock::DcRelease{InletLock::DcSession::StopAcknowledged, 0.0, true, next}, f.now);
        f.lock.decide(Hook::Wake, Policy::LockOnPlug, f.now);
        CHECK(f.commands == std::vector{Command::Lock});
        CHECK(f.lock.power_permitted());
    }
}

TEST_CASE("Removal requires Unlocked from the physical provider even if charging is bypassed", "[inlet]") {
    InletLock bypass;
    CHECK_FALSE(bypass.removal_permitted());
    Fixture f;
    f.lock.decide(Hook::Plug, Policy::None, f.now);
    CHECK_FALSE(f.lock.removal_permitted());
    f.lock.feedback(Raw::Unlocked, f.now);
    CHECK_FALSE(f.lock.removal_permitted());
    f.lock.feedback(Raw::Locked, f.now);
    f.lock.feedback(Raw::Unlocked, f.now);
    CHECK_FALSE(f.lock.removal_permitted());
    f.lock.release(InletLock::AcRelease{true, true, true}, f.now);
    CHECK_FALSE(f.lock.removal_permitted());
    f.lock.feedback(Raw::Unlocked, f.now);
    CHECK(f.lock.removal_permitted());
}

TEST_CASE("A bypassed inlet still follows the electrical release gate each plug", "[inlet]") {
    Fixture f;
    SECTION("no provider") {
        f.lock = InletLock{};
    }
    SECTION("no actuator policy") {
    }
    for (int plug = 0; plug < 2; ++plug) {
        f.lock.decide(Hook::Plug, Policy::None, f.now);
        REQUIRE(f.lock.power_permitted());
        CHECK_FALSE(f.lock.removal_permitted());
        f.lock.release(InletLock::AcRelease{true, false, true}, f.now);
        CHECK(f.lock.state() == State::Locked);
        f.lock.release(InletLock::AcRelease{true, true, true}, f.now);
        CHECK(f.lock.state() == State::Unlocked);
        CHECK(f.lock.removal_permitted());
        CHECK_FALSE(f.lock.power_permitted());
        CHECK(f.commands.empty());
    }
}

TEST_CASE("A trusted actuator still needs fresh unlock feedback after policy bypass", "[inlet]") {
    Fixture f;
    f.lock = InletLock(0ms, [&](Command cmd) { f.commands.push_back(cmd); });
    f.lock.decide(Hook::Plug, Policy::LockOnPlug, f.now);
    f.lock.decide(Hook::Wake, Policy::None, f.now);
    f.lock.release(InletLock::AcRelease{true, true, true}, f.now);
    CHECK(f.commands == std::vector{Command::Lock, Command::Unlock});
    CHECK_FALSE(f.lock.removal_permitted());
}
