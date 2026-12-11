// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

// Pins that the errors libocpp knows for OCPP 1.6 never diverge from the errors that are active in EVerest: random
// sequences of errors, of the evse_manager/Inoperative an EvseManager derives from them, of deliveries in any order
// the framework allows, and of libocpp restarts run against the state machine of libocpp.

#include "v16_error_test_helpers.hpp"

#include <everest/ocpp_module_common/error_mapping.hpp>
#include <everest/util/async/monitor.hpp>
#include <ocpp/v16/charge_point_state_machine.hpp>
#include <v16_error_reporter.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace ocpp_multi;
using namespace v16_error_test;
using namespace std::chrono_literals;
using Everest::error::Error;
using ocpp::v16::ChargePointStatus;

// never elapses on its own within a test
constexpr auto HOLD = std::chrono::milliseconds(1h);
const std::vector<std::int32_t> EVSES{1, 2};

struct Source {
    std::string name;
    std::string type;
    std::string sub_type;
    bool blocks_charging;
};

const std::vector<Source> SOURCES{{"rcd", "ac_rcd/MREC2GroundFailure", "", true},
                                  {"fan", "evse_board_support/VendorError", "Fan", true},
                                  {"warn", "evse_board_support/VendorWarning", "fan", false}};

enum class Kind {
    Raise,
    Update,
    Clear
};

struct Event {
    Kind kind;
    std::int32_t evse_id;
    Error error;
};

// evse_manager/Inoperative as the EvseManager of one EVSE raises, updates and clears it
class EvseManagerModel {
public:
    explicit EvseManagerModel(std::int32_t evse_id) : m_evse_id(evse_id) {
    }

    std::optional<Event> on_raised(const Error& error) {
        m_blocking.push_back(error);
        return refresh();
    }

    std::optional<Event> on_cleared(const Error& error) {
        const auto count = m_blocking.size();
        m_blocking.erase(std::remove_if(m_blocking.begin(), m_blocking.end(),
                                        [&error](const Error& entry) { return entry.uuid == error.uuid; }),
                         m_blocking.end());
        return count != m_blocking.size() ? refresh() : std::nullopt;
    }

    const std::optional<Error>& inoperative() const {
        return m_inoperative;
    }

private:
    std::optional<Event> refresh() {
        if (m_blocking.empty()) {
            const auto cleared = std::exchange(m_inoperative, std::nullopt);
            return cleared.has_value() ? std::optional<Event>(Event{Kind::Clear, m_evse_id, cleared.value()})
                                       : std::nullopt;
        }
        const auto kind = m_inoperative.has_value() ? Kind::Update : Kind::Raise;
        auto error = make_error(
            "evse_manager/Inoperative", m_blocking.front().type, {},
            ImplementationIdentifier("evse_manager_" + std::to_string(m_evse_id), "evse", Mapping(m_evse_id)),
            "inoperative", "EVerest");
        error.uuid = m_inoperative.has_value()
                         ? m_inoperative->uuid
                         : Everest::error::UUID("inop-" + std::to_string(m_evse_id) + "-" + std::to_string(m_raised++));
        for (const auto& cause : m_blocking) {
            error.caused_by.push_back(cause.uuid);
        }
        m_inoperative = error;
        return Event{kind, m_evse_id, error};
    }

    std::int32_t m_evse_id;
    std::vector<Error> m_blocking;
    std::optional<Error> m_inoperative;
    std::uint32_t m_raised{0};
};

class Rig {
public:
    Rig(V16ErrorReporter::Mode mode, std::uint32_t seed, bool stop_is_announced = true) :
        m_mode(mode), m_random(seed), m_stop_is_announced(stop_is_announced) {
        for (const auto evse_id : EVSES) {
            m_evse_managers.emplace(evse_id, EvseManagerModel(evse_id));
        }
        forget_libocpp_errors();
    }

    void run(std::uint32_t steps) {
        for (std::uint32_t step = 0; step < steps; ++step) {
            const auto action = pick(100);
            if (action < 40) {
                toggle(EVSES.at(pick(EVSES.size())), pick(SOURCES.size()));
            } else if (action < 80) {
                deliver_one();
            } else if (action < 88) {
                let_hold_time_pass();
            } else if (action < 94) {
                restart();
            } else {
                settle_and_check();
            }
        }
        settle_and_check();

        for (const auto evse_id : EVSES) {
            for (std::size_t source = 0; source < SOURCES.size(); ++source) {
                if (m_active.count({evse_id, source}) != 0) {
                    toggle(evse_id, source);
                }
            }
        }
        settle_and_check();
        EXPECT_TRUE(m_known.empty()) << history();
    }

    void toggle(std::int32_t evse_id, std::size_t source_index) {
        const auto& source = SOURCES.at(source_index);
        auto& evse_manager = m_evse_managers.at(evse_id);
        const auto active = m_active.find({evse_id, source_index});
        std::optional<Event> inoperative;
        if (active != m_active.end()) {
            queue_of_errors(evse_id).push_back({Kind::Clear, evse_id, active->second});
            inoperative = evse_manager.on_cleared(active->second);
            m_active.erase(active);
        } else {
            auto error =
                make_error(source.type, "msg", source.sub_type,
                           ImplementationIdentifier("bsp_" + std::to_string(evse_id), "main", Mapping(evse_id, 1)));
            error.uuid =
                Everest::error::UUID(source.name + "-" + std::to_string(evse_id) + "-" + std::to_string(m_raised++));
            m_active.emplace(std::make_pair(evse_id, source_index), error);
            queue_of_errors(evse_id).push_back({Kind::Raise, evse_id, error});
            if (source.blocks_charging) {
                inoperative = evse_manager.on_raised(error);
            }
        }
        if (inoperative.has_value()) {
            queue_of_inoperative(evse_id).push_back(inoperative.value());
        }
    }

    // the framework keeps the order of the messages of one module, not of two
    bool deliver_one() {
        std::vector<std::deque<Event>*> pending;
        for (auto& [key, queue] : m_queues) {
            if (!queue.empty()) {
                pending.push_back(&queue);
            }
        }
        if (pending.empty()) {
            return false;
        }
        auto& queue = *pending.at(pick(pending.size()));
        const auto event = queue.front();
        queue.pop_front();
        deliver(event);
        return true;
    }

    void deliver(const Event& event) {
        const auto& uuid = event.error.uuid.uuid;
        switch (event.kind) {
        case Kind::Raise:
            m_history.push_back("raise " + uuid);
            m_reporter.raise(event.evse_id, event.error, m_mode, m_raised_callback, m_cleared_callback);
            break;
        case Kind::Update:
            m_history.push_back("update " + uuid);
            m_reporter.update(event.evse_id, event.error, m_mode, m_raised_callback, m_updated_callback,
                              m_cleared_callback);
            break;
        case Kind::Clear:
            m_history.push_back("clear " + uuid);
            m_reporter.clear(event.evse_id, event.error, m_mode, m_raised_callback, m_cleared_callback);
            break;
        }
    }

    void let_hold_time_pass() {
        m_history.emplace_back("hold time passes");
        m_reporter.report_due(std::chrono::steady_clock::now() + 2 * HOLD);
    }

    // libocpp is stopped and started again while errors keep arriving
    void restart() {
        m_history.emplace_back("stop");
        if (m_stop_is_announced) {
            m_reporter.reset();
        }
        deliver_some();
        m_history.emplace_back("libocpp starts");
        forget_libocpp_errors();
        deliver_some();
        m_history.emplace_back("replay");
        m_reporter.replay(m_mode, m_raised_callback);
    }

    void settle_and_check() {
        while (deliver_one()) {
        }
        let_hold_time_pass();
        SCOPED_TRACE(history());

        EXPECT_EQ(m_unknown_clears, 0);
        EXPECT_EQ(m_unknown_updates, 0);
        EXPECT_EQ(m_repeated_raises, 0);

        std::set<std::string> active;
        for (const auto& [key, error] : m_active) {
            active.insert(error.uuid.uuid);
        }
        for (const auto evse_id : EVSES) {
            const auto& inoperative = m_evse_managers.at(evse_id).inoperative();
            EXPECT_EQ(m_states.get_state(evse_id) == ChargePointStatus::Faulted, inoperative.has_value())
                << "EVSE " << evse_id;
            if (inoperative.has_value()) {
                active.insert(inoperative->uuid.uuid);
            }
        }

        // the uuid of a report starts with the uuid of the error it reports
        for (const auto& [connector, uuid] : m_known) {
            EXPECT_EQ(active.count(uuid.substr(0, uuid.find('/'))), 1) << "libocpp still knows " << uuid;
        }
        for (const auto& [key, error] : m_active) {
            const auto evse_id = key.first;
            const auto& uuid = error.uuid.uuid;
            EXPECT_TRUE(m_known.count({evse_id, uuid}) != 0 or
                        m_known.count({evse_id, uuid + "/faulted/" + std::to_string(evse_id)}) != 0)
                << "libocpp does not know " << uuid;
        }
    }

    ChargePointStatus state_of(std::int32_t evse_id) {
        return m_states.get_state(evse_id);
    }

    void forget_libocpp_errors() {
        std::map<int, ChargePointStatus> initial{{0, ChargePointStatus::Available}};
        for (const auto evse_id : EVSES) {
            initial.emplace(evse_id, ChargePointStatus::Available);
        }
        m_states.reset(initial);
        m_known.clear();
    }

    V16ErrorReporter& reporter() {
        return m_reporter;
    }

    const V16ErrorReporter::raised_t& raised_callback() const {
        return m_raised_callback;
    }

private:
    std::size_t pick(std::size_t count) {
        return std::uniform_int_distribution<std::size_t>(0, count - 1)(m_random);
    }

    void deliver_some() {
        for (auto count = pick(4); count > 0; --count) {
            deliver_one();
        }
    }

    std::deque<Event>& queue_of_errors(std::int32_t evse_id) {
        return m_queues[{evse_id, false}];
    }

    std::deque<Event>& queue_of_inoperative(std::int32_t evse_id) {
        return m_queues[{evse_id, true}];
    }

    std::string history() const {
        std::string text = "history:";
        for (const auto& entry : m_history) {
            text += "\n  " + entry;
        }
        return text;
    }

    V16ErrorReporter::Mode m_mode;
    std::mt19937 m_random;
    bool m_stop_is_announced;

    ocpp::v16::ChargePointStates m_states{[](int, ocpp::v16::ChargePointErrorCode, ChargePointStatus,
                                             const ocpp::DateTime&, const std::optional<ocpp::CiString<50>>&,
                                             const std::optional<ocpp::CiString<255>>&,
                                             const std::optional<ocpp::CiString<50>>&) {},
                                          false};
    // connector and uuid of the errors libocpp knows
    std::set<std::pair<std::int32_t, std::string>> m_known;
    std::uint32_t m_unknown_clears{0};
    std::uint32_t m_unknown_updates{0};
    std::uint32_t m_repeated_raises{0};

    V16ErrorReporter::raised_t m_raised_callback = [this](std::int32_t evse_id, const ocpp::v16::ErrorInfo& info) {
        m_history.push_back("  libocpp: " + std::string(info.is_fault ? "fault " : "error ") + info.uuid);
        if (!m_known.emplace(evse_id, info.uuid).second) {
            ++m_repeated_raises;
        }
        m_states.submit_error(evse_id, info);
    };
    V16ErrorReporter::raised_t m_updated_callback = [this](std::int32_t evse_id, const ocpp::v16::ErrorInfo& info) {
        m_history.push_back("  libocpp: updated " + info.uuid);
        if (m_known.count({evse_id, info.uuid}) == 0) {
            ++m_unknown_updates;
        }
        m_states.submit_error_updated(evse_id, info);
    };
    V16ErrorReporter::cleared_t m_cleared_callback = [this](std::int32_t evse_id, const std::string& uuid) {
        m_history.push_back("  libocpp: cleared " + uuid);
        if (m_known.erase({evse_id, uuid}) == 0) {
            ++m_unknown_clears;
        }
        m_states.submit_error_cleared(evse_id, uuid);
    };

    std::map<std::int32_t, EvseManagerModel> m_evse_managers;
    // by EVSE and index in SOURCES
    std::map<std::pair<std::int32_t, std::size_t>, Error> m_active;
    // by EVSE and whether it is the queue of its EvseManager
    std::map<std::pair<std::int32_t, bool>, std::deque<Event>> m_queues;
    std::uint32_t m_raised{0};
    std::vector<std::string> m_history;

    V16ErrorReporter m_reporter{[](const Error& error) { return ocpp_module_common::to_v16_error_info(error); },
                                [](const Error& error) {
                                    auto info = ocpp_module_common::to_v16_error_info(error);
                                    info.info =
                                        ocpp::CiString<50>("caused_by:" + error.type, ocpp::StringTooLarge::Truncate);
                                    return info;
                                }};
};

constexpr std::uint32_t SEEDS = 300;
constexpr std::uint32_t STEPS = 400;

TEST(V16ErrorReporterSyncTest, LibocppFollowsTheErrorsOfEverestByDefault) {
    for (std::uint32_t seed = 0; seed < SEEDS and !testing::Test::HasFailure(); ++seed) {
        SCOPED_TRACE("seed " + std::to_string(seed));
        Rig rig({}, seed);
        rig.run(STEPS);
    }
}

TEST(V16ErrorReporterSyncTest, LibocppFollowsTheErrorsOfEverestWithAHoldTime) {
    for (std::uint32_t seed = 0; seed < SEEDS and !testing::Test::HasFailure(); ++seed) {
        SCOPED_TRACE("seed " + std::to_string(seed));
        Rig rig({true, HOLD}, seed);
        rig.run(STEPS);
    }
}

// evse_manager/Inoperative is updated between the stop of libocpp and the replay that follows its start
TEST(V16ErrorReporterSyncTest, InoperativeUpdatedWhileLibocppIsRestartedLeavesNoFaultBehind) {
    Rig rig({}, 0);
    rig.toggle(1, 0);
    rig.settle_and_check();
    ASSERT_EQ(rig.state_of(1), ChargePointStatus::Faulted);

    rig.reporter().reset();
    rig.forget_libocpp_errors();
    rig.toggle(1, 1);
    rig.toggle(1, 0);
    while (rig.deliver_one()) {
    }
    rig.reporter().replay({}, rig.raised_callback());
    EXPECT_EQ(rig.state_of(1), ChargePointStatus::Faulted);

    rig.toggle(1, 1);
    rig.settle_and_check();
    EXPECT_EQ(rig.state_of(1), ChargePointStatus::Available);
}

// errors arrive on the threads of their modules while the hold timer reports and the OCPP service is restarted
class V16ErrorReporterConcurrencyTest : public testing::TestWithParam<std::chrono::milliseconds> {
protected:
    static constexpr std::uint32_t ROUNDS = 200;

    V16ErrorReporter::Mode mode() const {
        return {GetParam() > 0ms, GetParam()};
    }

    void run_errors_of(std::int32_t evse_id) {
        const auto evse = std::to_string(evse_id);
        for (std::uint32_t round = 0; round < ROUNDS; ++round) {
            const auto suffix = "-" + evse + "-" + std::to_string(round);
            auto rcd = make_error("ac_rcd/MREC2GroundFailure", "msg", {},
                                  ImplementationIdentifier("bsp_" + evse, "main", Mapping(evse_id, 1)));
            rcd.uuid = Everest::error::UUID("rcd" + suffix);
            auto inoperative =
                make_error("evse_manager/Inoperative", rcd.type, {},
                           ImplementationIdentifier("evse_manager_" + evse, "evse", Mapping(evse_id)), "inoperative");
            inoperative.uuid = Everest::error::UUID("inop" + suffix);
            inoperative.caused_by.push_back(rcd.uuid);
            auto updated = inoperative;
            updated.description = "updated";

            m_reporter.raise(evse_id, rcd, mode(), m_raised, m_cleared);
            m_reporter.raise(evse_id, inoperative, mode(), m_raised, m_cleared);
            std::this_thread::yield();
            m_reporter.update(evse_id, updated, mode(), m_raised, m_updated, m_cleared);
            m_reporter.clear(evse_id, rcd, mode(), m_raised, m_cleared);
            m_reporter.clear(evse_id, updated, mode(), m_raised, m_cleared);
        }
    }

    void restart_repeatedly() {
        for (std::uint32_t round = 0; round < ROUNDS / 4; ++round) {
            m_reporter.reset();
            m_libocpp.handle()->known.clear();
            m_reporter.replay(mode(), m_raised);
            std::this_thread::sleep_for(1ms);
        }
    }

    struct Libocpp {
        std::set<std::pair<std::int32_t, std::string>> known;
        std::uint32_t unknown_clears{0};
        std::uint32_t unknown_updates{0};
        std::uint32_t repeated_raises{0};
    };
    everest::lib::util::monitor<Libocpp> m_libocpp;

    V16ErrorReporter::raised_t m_raised = [this](std::int32_t evse_id, const ocpp::v16::ErrorInfo& info) {
        auto libocpp = m_libocpp.handle();
        if (!libocpp->known.emplace(evse_id, info.uuid).second) {
            ++libocpp->repeated_raises;
        }
    };
    V16ErrorReporter::raised_t m_updated = [this](std::int32_t evse_id, const ocpp::v16::ErrorInfo& info) {
        auto libocpp = m_libocpp.handle();
        if (libocpp->known.count({evse_id, info.uuid}) == 0) {
            ++libocpp->unknown_updates;
        }
    };
    V16ErrorReporter::cleared_t m_cleared = [this](std::int32_t evse_id, const std::string& uuid) {
        auto libocpp = m_libocpp.handle();
        if (libocpp->known.erase({evse_id, uuid}) == 0) {
            ++libocpp->unknown_clears;
        }
    };

    V16ErrorReporter m_reporter{[](const Error& error) { return ocpp_module_common::to_v16_error_info(error); },
                                [](const Error& error) { return ocpp_module_common::to_v16_error_info(error); }};
};

TEST_P(V16ErrorReporterConcurrencyTest, LibocppKnowsNoErrorOnceAllAreCleared) {
    std::vector<std::thread> threads;
    for (const auto evse_id : EVSES) {
        threads.emplace_back([this, evse_id]() { run_errors_of(evse_id); });
    }
    threads.emplace_back([this]() { restart_repeatedly(); });
    for (auto& thread : threads) {
        thread.join();
    }
    // the errors that are still held are reported and cleared
    m_reporter.report_due(std::chrono::steady_clock::now() + GetParam());

    auto libocpp = m_libocpp.handle();
    EXPECT_TRUE(libocpp->known.empty());
    EXPECT_EQ(libocpp->unknown_clears, 0);
    EXPECT_EQ(libocpp->unknown_updates, 0);
    EXPECT_EQ(libocpp->repeated_raises, 0);
}

INSTANTIATE_TEST_SUITE_P(HoldTimes, V16ErrorReporterConcurrencyTest, testing::Values(0ms, 2ms));

} // namespace
