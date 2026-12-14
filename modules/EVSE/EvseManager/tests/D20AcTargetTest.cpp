// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <vector>

#include "d20_ac_target.hpp"

namespace {

using module::D20AcTarget;
using types::iso15118::ServiceCategory;

TEST(D20AcTargetTest, ac_selection_sends_the_last_max_current_at_once) {
    for (const auto service :
         {ServiceCategory::AC, ServiceCategory::AC_BPT, ServiceCategory::AC_DER_IEC, ServiceCategory::AC_DER_SAE}) {
        std::vector<float> sent;
        D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

        target.update(16.0f);
        target.update(10.0f);
        EXPECT_TRUE(sent.empty());

        target.select(service);
        EXPECT_EQ(sent, std::vector<float>{10.0f}) << service_category_to_string(service);
    }
}

TEST(D20AcTargetTest, ac_selection_without_a_max_current_sends_the_next_one) {
    std::vector<float> sent;
    D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

    target.select(ServiceCategory::AC);
    EXPECT_TRUE(sent.empty());

    target.update(5.0f);
    EXPECT_EQ(sent, std::vector<float>{5.0f});
}

TEST(D20AcTargetTest, clear_stops_sending) {
    std::vector<float> sent;
    D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

    target.select(ServiceCategory::AC);
    target.update(5.0f);
    target.clear();
    target.update(6.0f);
    EXPECT_EQ(sent, std::vector<float>{5.0f});
}

TEST(D20AcTargetTest, dc_selection_sends_nothing) {
    std::vector<float> sent;
    D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

    target.update(16.0f);
    target.select(ServiceCategory::DC);
    target.update(20.0f);
    EXPECT_TRUE(sent.empty());

    target.select(ServiceCategory::AC);
    EXPECT_EQ(sent, std::vector<float>{20.0f});
}

TEST(D20AcTargetTest, export_current_is_not_replayed_to_a_service_without_export) {
    std::vector<float> sent;
    D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

    target.update(-10.0f);
    target.select(ServiceCategory::AC);
    EXPECT_TRUE(sent.empty());

    target.update(-8.0f);
    EXPECT_TRUE(sent.empty());

    target.update(6.0f);
    EXPECT_EQ(sent, std::vector<float>{6.0f});
}

TEST(D20AcTargetTest, export_current_is_replayed_to_an_export_service) {
    for (const auto service : {ServiceCategory::AC_BPT, ServiceCategory::AC_DER_IEC, ServiceCategory::AC_DER_SAE}) {
        std::vector<float> sent;
        D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

        target.update(-10.0f);
        target.select(service);
        EXPECT_EQ(sent, std::vector<float>{-10.0f}) << service_category_to_string(service);
    }
}

TEST(D20AcTargetTest, reselection_after_clear_sends_the_current_after_the_clear) {
    std::vector<float> sent;
    D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

    target.select(ServiceCategory::AC);
    target.update(5.0f);
    target.clear();
    target.update(6.0f);
    target.select(ServiceCategory::AC);
    EXPECT_EQ(sent, (std::vector<float>{5.0f, 6.0f}));
}

TEST(D20AcTargetTest, two_updates_in_one_selection_are_sent_in_order) {
    std::vector<float> sent;
    D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

    target.select(ServiceCategory::AC_BPT);
    target.update(16.0f);
    target.update(-10.0f);
    EXPECT_EQ(sent, (std::vector<float>{16.0f, -10.0f}));
}

TEST(D20AcTargetTest, update_reports_the_selected_service) {
    D20AcTarget target([](float) {});

    EXPECT_FALSE(target.update(5.0f).has_value());
    target.select(ServiceCategory::DC);
    EXPECT_EQ(target.update(5.0f), ServiceCategory::DC);
    target.clear();
    EXPECT_FALSE(target.selected().has_value());
}

// Holds the first send until opened. Declare a JoinOnExit after the target under test: it is destroyed first,
// opens the gate and joins every task, so no exit path, a failed expectation included, leaves a thread running
// inside a destroyed target.
class BlockedFirstSend {
public:
    BlockedFirstSend() : gate(release.get_future().share()) {
    }

    void join() {
        open();
        for (auto& task : tasks) {
            task.wait();
        }
    }

    void send(float ampere) {
        if (not blocked.exchange(true)) {
            entered.set_value();
            gate.wait();
        }
        std::lock_guard lock(mutex);
        sent.push_back(ampere);
    }

    D20AcTarget::Send sender() {
        return [this](float ampere) { send(ampere); };
    }

    bool wait_entered() {
        return entered.get_future().wait_for(DEADLINE) == std::future_status::ready;
    }

    static bool is_ready(const std::shared_future<void>& task) {
        return task.wait_for(DEADLINE) == std::future_status::ready;
    }

    void open() {
        if (not opened.exchange(true)) {
            release.set_value();
        }
    }

    template <typename F> std::shared_future<void> run(F&& f) {
        tasks.push_back(std::async(std::launch::async, std::forward<F>(f)).share());
        return tasks.back();
    }

    std::vector<float> sent_values() {
        std::lock_guard lock(mutex);
        return sent;
    }

    static constexpr std::chrono::seconds DEADLINE{10};

private:
    std::promise<void> release;
    std::promise<void> entered;
    std::shared_future<void> gate;
    std::atomic<bool> blocked{false};
    std::atomic<bool> opened{false};
    std::mutex mutex;
    std::vector<float> sent;
    std::vector<std::shared_future<void>> tasks;
};

struct JoinOnExit {
    BlockedFirstSend& gate;
    ~JoinOnExit() {
        gate.join();
    }
};

TEST(D20AcTargetTest, clear_does_not_wait_for_a_blocked_send) {
    BlockedFirstSend gate;
    D20AcTarget target(gate.sender());
    JoinOnExit join{gate};

    target.update(5.0f);
    gate.run([&target] { target.select(ServiceCategory::AC); });
    ASSERT_TRUE(gate.wait_entered());

    // The send is blocked until opened, so clear() returning at all proves it does not wait for it.
    auto cleared = gate.run([&target] { target.clear(); });
    ASSERT_TRUE(BlockedFirstSend::is_ready(cleared));
    std::optional<ServiceCategory> after_clear = ServiceCategory::AC;
    auto read = gate.run([&] { after_clear = target.selected(); });
    ASSERT_TRUE(BlockedFirstSend::is_ready(read));
    EXPECT_FALSE(after_clear.has_value());
    EXPECT_TRUE(gate.sent_values().empty());
}

TEST(D20AcTargetTest, clear_drops_targets_queued_behind_a_blocked_send) {
    BlockedFirstSend gate;
    D20AcTarget target(gate.sender());
    JoinOnExit join{gate};

    target.select(ServiceCategory::AC);
    auto first = gate.run([&target] { target.update(5.0f); });
    ASSERT_TRUE(gate.wait_entered());

    auto second = gate.run([&target] {
        target.update(6.0f);
        target.clear();
    });
    ASSERT_TRUE(BlockedFirstSend::is_ready(second));
    gate.open();
    ASSERT_TRUE(BlockedFirstSend::is_ready(first));
    EXPECT_EQ(gate.sent_values(), std::vector<float>{5.0f});
}

TEST(D20AcTargetTest, only_the_latest_target_is_sent_after_a_blocked_send) {
    BlockedFirstSend gate;
    D20AcTarget target(gate.sender());
    JoinOnExit join{gate};

    target.select(ServiceCategory::AC_BPT);
    auto first = gate.run([&target] { target.update(5.0f); });
    ASSERT_TRUE(gate.wait_entered());

    auto queued = gate.run([&target] {
        target.update(16.0f);
        target.update(12.0f);
        target.update(-10.0f);
    });
    ASSERT_TRUE(BlockedFirstSend::is_ready(queued));
    gate.open();
    ASSERT_TRUE(BlockedFirstSend::is_ready(first));
    EXPECT_EQ(gate.sent_values(), (std::vector<float>{5.0f, -10.0f}));
}

TEST(D20AcTargetTest, many_updates_behind_a_blocked_send_cost_one_more_send) {
    BlockedFirstSend gate;
    D20AcTarget target(gate.sender());
    JoinOnExit join{gate};

    target.select(ServiceCategory::AC);
    auto first = gate.run([&target] { target.update(0.0f); });
    ASSERT_TRUE(gate.wait_entered());

    auto queued = gate.run([&target] {
        for (int i = 1; i <= 10; ++i) {
            target.update(static_cast<float>(i));
        }
    });
    ASSERT_TRUE(BlockedFirstSend::is_ready(queued));
    gate.open();
    ASSERT_TRUE(BlockedFirstSend::is_ready(first));
    EXPECT_EQ(gate.sent_values(), (std::vector<float>{0.0f, 10.0f}));
}

TEST(D20AcTargetTest, reselection_with_queued_targets_drops_them) {
    BlockedFirstSend gate;
    D20AcTarget target(gate.sender());
    JoinOnExit join{gate};

    target.select(ServiceCategory::AC);
    auto first = gate.run([&target] { target.update(5.0f); });
    ASSERT_TRUE(gate.wait_entered());

    auto queued = gate.run([&target] {
        target.update(6.0f);
        target.update(7.0f);
        target.select(ServiceCategory::AC);
    });
    ASSERT_TRUE(BlockedFirstSend::is_ready(queued));
    gate.open();
    ASSERT_TRUE(BlockedFirstSend::is_ready(first));
    EXPECT_EQ(gate.sent_values(), (std::vector<float>{5.0f, 7.0f}));
}

TEST(D20AcTargetTest, plain_ac_reselection_drops_a_queued_export_target) {
    BlockedFirstSend gate;
    D20AcTarget target(gate.sender());
    JoinOnExit join{gate};

    target.select(ServiceCategory::AC_BPT);
    auto first = gate.run([&target] { target.update(5.0f); });
    ASSERT_TRUE(gate.wait_entered());

    auto queued = gate.run([&target] {
        target.update(-10.0f);
        target.select(ServiceCategory::AC);
    });
    ASSERT_TRUE(BlockedFirstSend::is_ready(queued));
    gate.open();
    ASSERT_TRUE(BlockedFirstSend::is_ready(first));
    EXPECT_EQ(gate.sent_values(), std::vector<float>{5.0f});
}

TEST(D20AcTargetTest, reselection_right_after_clear_sends_the_cached_current_again) {
    std::vector<float> sent;
    D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

    target.select(ServiceCategory::AC);
    target.update(5.0f);
    target.clear();
    target.select(ServiceCategory::AC);
    EXPECT_EQ(sent, (std::vector<float>{5.0f, 5.0f}));
}

TEST(D20AcTargetTest, a_failed_send_does_not_strand_the_target_queued_behind_it) {
    BlockedFirstSend gate;
    std::atomic<bool> failed{false};
    D20AcTarget target(module::logging_send_errors([&](float ampere) {
        if (not failed.exchange(true)) {
            gate.send(ampere);
            throw std::runtime_error("CmdTimeout");
        }
        gate.send(ampere);
    }));
    JoinOnExit join{gate};

    target.select(ServiceCategory::AC);
    auto first = gate.run([&target] { EXPECT_NO_THROW(target.update(5.0f)); });
    ASSERT_TRUE(gate.wait_entered());

    auto second = gate.run([&target] { target.update(6.0f); });
    ASSERT_TRUE(BlockedFirstSend::is_ready(second));
    gate.open();
    ASSERT_TRUE(BlockedFirstSend::is_ready(first));
    EXPECT_EQ(gate.sent_values(), (std::vector<float>{5.0f, 6.0f}));

    // the sender was released: the next update is sent by its own caller
    target.update(7.0f);
    EXPECT_EQ(gate.sent_values(), (std::vector<float>{5.0f, 6.0f, 7.0f}));
}

TEST(D20AcTargetTest, a_send_that_throws_once_does_not_block_the_next_update) {
    std::vector<float> sent;
    bool first = true;
    D20AcTarget target(module::logging_send_errors([&](float ampere) {
        if (std::exchange(first, false)) {
            throw std::runtime_error("CmdTimeout");
        }
        sent.push_back(ampere);
    }));

    target.select(ServiceCategory::AC);
    EXPECT_NO_THROW(target.update(5.0f));
    EXPECT_TRUE(sent.empty());
    target.update(6.0f);
    EXPECT_EQ(sent, std::vector<float>{6.0f});
}

TEST(D20AcTargetTest, a_send_that_throws_a_non_standard_exception_releases_the_sender) {
    BlockedFirstSend gate;
    std::atomic<bool> failed{false};
    D20AcTarget target(module::logging_send_errors([&](float ampere) {
        if (not failed.exchange(true)) {
            gate.send(ampere);
            throw 42;
        }
        gate.send(ampere);
    }));
    JoinOnExit join{gate};

    target.select(ServiceCategory::AC);
    std::atomic<bool> threw{false};
    auto first = gate.run([&] {
        try {
            target.update(5.0f);
        } catch (int) {
            threw = true;
        }
    });
    ASSERT_TRUE(gate.wait_entered());

    auto second = gate.run([&target] { target.update(6.0f); });
    ASSERT_TRUE(BlockedFirstSend::is_ready(second));
    gate.open();
    ASSERT_TRUE(BlockedFirstSend::is_ready(first));
    EXPECT_TRUE(threw);
    EXPECT_EQ(gate.sent_values(), (std::vector<float>{5.0f, 6.0f}));

    target.update(7.0f);
    EXPECT_EQ(gate.sent_values(), (std::vector<float>{5.0f, 6.0f, 7.0f}));
}

TEST(D20AcTargetTest, a_rejected_update_drops_the_older_queued_target) {
    BlockedFirstSend gate;
    D20AcTarget target(gate.sender());
    JoinOnExit join{gate};

    target.select(ServiceCategory::AC);
    auto first = gate.run([&target] { target.update(5.0f); });
    ASSERT_TRUE(gate.wait_entered());

    auto queued = gate.run([&target] {
        target.update(16.0f);
        target.update(-10.0f);
    });
    ASSERT_TRUE(BlockedFirstSend::is_ready(queued));
    gate.open();
    ASSERT_TRUE(BlockedFirstSend::is_ready(first));
    EXPECT_EQ(gate.sent_values(), std::vector<float>{5.0f});
}

TEST(D20AcTargetTest, update_reports_the_service_it_sent_to_after_a_concurrent_clear) {
    BlockedFirstSend gate;
    D20AcTarget target(gate.sender());
    JoinOnExit join{gate};

    target.select(ServiceCategory::AC);
    std::optional<ServiceCategory> reported;
    auto first = gate.run([&] { reported = target.update(5.0f); });
    ASSERT_TRUE(gate.wait_entered());

    auto cleared = gate.run([&target] { target.clear(); });
    ASSERT_TRUE(BlockedFirstSend::is_ready(cleared));
    gate.open();
    ASSERT_TRUE(BlockedFirstSend::is_ready(first));
    EXPECT_EQ(reported, ServiceCategory::AC);
}

TEST(D20AcTargetTest, ac_target_power_scales_by_the_phases_of_the_direction) {
    types::evse_board_support::HardwareCapabilities caps{};
    caps.max_phase_count_import = 3;
    caps.max_phase_count_export = 1;

    EXPECT_FLOAT_EQ(module::ac_target_power_W(-10.0f, caps, 230.0), -2300.0f);
    EXPECT_FLOAT_EQ(module::ac_target_power_W(10.0f, caps, 230.0), 6900.0f);
}

} // namespace
