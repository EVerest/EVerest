// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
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
    for (const auto service : {ServiceCategory::DC, ServiceCategory::DC_BPT}) {
        std::vector<float> sent;
        D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

        target.update(16.0f);
        target.select(service);
        EXPECT_TRUE(sent.empty()) << service_category_to_string(service);
        EXPECT_EQ(target.update(20.0f), service);
        EXPECT_TRUE(sent.empty()) << service_category_to_string(service);

        target.select(ServiceCategory::AC);
        EXPECT_EQ(sent, std::vector<float>{20.0f}) << service_category_to_string(service);
    }
}

TEST(D20AcTargetTest, nonnegative_updates_are_sent_to_every_ac_service) {
    for (const auto service :
         {ServiceCategory::AC, ServiceCategory::AC_BPT, ServiceCategory::AC_DER_IEC, ServiceCategory::AC_DER_SAE}) {
        std::vector<float> sent;
        D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

        target.select(service);
        EXPECT_EQ(target.update(6.0f), service);
        EXPECT_EQ(target.update(10.0f), service);
        EXPECT_EQ(target.update(0.0f), service);
        EXPECT_EQ(sent, (std::vector<float>{6.0f, 10.0f, 0.0f})) << service_category_to_string(service);
    }
}

TEST(D20AcTargetTest, export_then_zero_updates_all_reach_the_ev) {
    for (const auto service : {ServiceCategory::AC_BPT, ServiceCategory::AC_DER_IEC, ServiceCategory::AC_DER_SAE}) {
        std::vector<float> sent;
        D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

        target.select(service);
        target.update(-10.0f);
        target.update(-8.0f);
        target.update(0.0f);
        EXPECT_EQ(sent, (std::vector<float>{-10.0f, -8.0f, 0.0f})) << service_category_to_string(service);
    }

    std::vector<float> sent;
    D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });
    target.select(ServiceCategory::AC);
    target.update(-10.0f);
    target.update(-8.0f);
    target.update(0.0f);
    EXPECT_EQ(sent, std::vector<float>{0.0f});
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

TEST(D20AcTargetTest, export_current_is_replayed_only_to_ac_bidirectional_services) {
    for (const auto service :
         {ServiceCategory::AC, ServiceCategory::AC_BPT, ServiceCategory::AC_DER_IEC, ServiceCategory::AC_DER_SAE}) {
        std::vector<float> sent;
        D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

        target.update(-10.0f);
        target.select(service);
        if (service == ServiceCategory::AC) {
            EXPECT_TRUE(sent.empty());
        } else {
            EXPECT_EQ(sent, std::vector<float>{-10.0f}) << service_category_to_string(service);
        }
    }
}

TEST(D20AcTargetTest, export_current_update_is_sent_only_to_ac_bidirectional_services) {
    for (const auto service :
         {ServiceCategory::AC, ServiceCategory::AC_BPT, ServiceCategory::AC_DER_IEC, ServiceCategory::AC_DER_SAE}) {
        std::vector<float> sent;
        D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

        target.select(service);
        target.update(-10.0f);
        if (service == ServiceCategory::AC) {
            EXPECT_TRUE(sent.empty());
        } else {
            EXPECT_EQ(sent, std::vector<float>{-10.0f}) << service_category_to_string(service);
        }
    }
}

TEST(D20AcTargetTest, export_current_left_by_a_bpt_session_is_sent_to_a_der_session_but_not_to_ac) {
    std::vector<float> sent;
    D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

    target.select(ServiceCategory::AC_BPT);
    target.update(-10.0f);
    EXPECT_EQ(sent, std::vector<float>{-10.0f});
    target.clear();

    target.select(ServiceCategory::AC_DER_IEC);
    EXPECT_EQ(sent, (std::vector<float>{-10.0f, -10.0f}));
    target.clear();
    target.select(ServiceCategory::AC_DER_SAE);
    EXPECT_EQ(sent, (std::vector<float>{-10.0f, -10.0f, -10.0f}));
    target.clear();
    target.select(ServiceCategory::AC);
    EXPECT_EQ(sent, (std::vector<float>{-10.0f, -10.0f, -10.0f}));
}

TEST(D20AcTargetTest, a_cached_zero_is_sent_at_selection_to_every_ac_service) {
    for (const auto service :
         {ServiceCategory::AC, ServiceCategory::AC_BPT, ServiceCategory::AC_DER_IEC, ServiceCategory::AC_DER_SAE}) {
        std::vector<float> sent;
        D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

        target.update(0.0f);
        EXPECT_TRUE(sent.empty()) << service_category_to_string(service);

        target.select(service);
        EXPECT_EQ(sent, std::vector<float>{0.0f}) << service_category_to_string(service);
    }
}

TEST(D20AcTargetTest, a_rejected_update_still_replaces_the_cached_current) {
    std::vector<float> sent;
    D20AcTarget target([&sent](float ampere) { sent.push_back(ampere); });

    target.select(ServiceCategory::AC);
    target.update(6.0f);
    target.update(-8.0f);
    EXPECT_EQ(sent, std::vector<float>{6.0f});

    target.select(ServiceCategory::AC_BPT);
    EXPECT_EQ(sent, (std::vector<float>{6.0f, -8.0f}));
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

// Blocks a send until open() is called or the deadline passes, so a failed expectation cannot hang a test. The
// calls under test must return before the gate is opened or expires, as the timeout assertions check.
class SendGate {
public:
    SendGate() : gate(release.get_future().share()) {
    }

    void send(float ampere) {
        entered.set_value();
        if (gate.wait_for(DEADLINE) != std::future_status::ready) {
            timed_out = true;
        }
        sent_in_gate = ampere;
    }

    bool wait_entered() {
        return entered.get_future().wait_for(DEADLINE) == std::future_status::ready;
    }

    void open() {
        if (not opened.exchange(true)) {
            release.set_value();
        }
    }

    static constexpr std::chrono::seconds DEADLINE{10};
    float sent_in_gate{0.0f};
    std::atomic<bool> timed_out{false};

private:
    std::promise<void> release;
    std::promise<void> entered;
    std::shared_future<void> gate;
    std::atomic<bool> opened{false};
};

// Declare it after the target, the gate and everything the thread captures: it is destroyed first, opens the
// gate and joins, so no exit path leaves the thread running.
struct Worker {
    SendGate& gate;
    std::thread thread;

    template <typename F> Worker(SendGate& gate, F&& f) : gate(gate), thread(std::forward<F>(f)) {
    }

    ~Worker() {
        gate.open();
        if (thread.joinable()) {
            thread.join();
        }
    }
};

TEST(D20AcTargetTest, clear_does_not_wait_for_a_blocked_send) {
    SendGate gate;
    D20AcTarget target([&gate](float ampere) { gate.send(ampere); });
    target.select(ServiceCategory::AC);
    std::promise<void> sent;
    Worker worker(gate, [&] {
        target.update(5.0f);
        sent.set_value();
    });
    ASSERT_TRUE(gate.wait_entered());

    // The timed_out assertions below tell a call that returned while the send was blocked from one that only
    // returned after the gate expired.
    target.clear();
    EXPECT_FALSE(target.selected().has_value());
    EXPECT_EQ(sent.get_future().wait_for(std::chrono::milliseconds(0)), std::future_status::timeout);

    gate.open();
    worker.thread.join();
    EXPECT_FALSE(gate.timed_out);
}

TEST(D20AcTargetTest, select_replay_does_not_hold_the_lock_during_its_send) {
    SendGate gate;
    D20AcTarget target([&gate](float ampere) { gate.send(ampere); });
    target.update(5.0f);
    Worker worker(gate, [&] { target.select(ServiceCategory::AC); });
    ASSERT_TRUE(gate.wait_entered());

    target.clear();
    EXPECT_FALSE(target.selected().has_value());

    gate.open();
    worker.thread.join();
    EXPECT_FALSE(gate.timed_out);
    EXPECT_FLOAT_EQ(gate.sent_in_gate, 5.0f);
}

TEST(D20AcTargetTest, update_reports_the_service_it_sent_to_after_a_concurrent_clear) {
    SendGate gate;
    D20AcTarget target([&gate](float ampere) { gate.send(ampere); });
    target.select(ServiceCategory::AC);
    std::optional<ServiceCategory> reported;
    std::promise<void> done;
    Worker worker(gate, [&] {
        reported = target.update(5.0f);
        done.set_value();
    });
    ASSERT_TRUE(gate.wait_entered());

    target.clear();
    gate.open();
    ASSERT_EQ(done.get_future().wait_for(SendGate::DEADLINE), std::future_status::ready);
    worker.thread.join();
    EXPECT_FALSE(gate.timed_out);
    EXPECT_EQ(reported, ServiceCategory::AC);
    EXPECT_FLOAT_EQ(gate.sent_in_gate, 5.0f);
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

TEST(D20AcTargetTest, a_send_that_throws_a_non_standard_exception_propagates_and_the_next_update_sends) {
    std::vector<float> sent;
    bool first = true;
    D20AcTarget target(module::logging_send_errors([&](float ampere) {
        if (std::exchange(first, false)) {
            throw 42;
        }
        sent.push_back(ampere);
    }));

    target.select(ServiceCategory::AC);
    EXPECT_THROW(target.update(5.0f), int);
    EXPECT_TRUE(sent.empty());
    target.update(6.0f);
    EXPECT_EQ(sent, std::vector<float>{6.0f});
}

TEST(D20AcTargetTest, ac_target_power_scales_by_the_phases_of_the_direction) {
    types::evse_board_support::HardwareCapabilities caps{};
    caps.max_phase_count_import = 3;
    caps.max_phase_count_export = 1;

    EXPECT_FLOAT_EQ(module::ac_target_power_W(-10.0f, caps, 230.0), -2300.0f);
    EXPECT_FLOAT_EQ(module::ac_target_power_W(10.0f, caps, 230.0), 6900.0f);
}

} // namespace
