// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <optional>

#include <gtest/gtest.h>

#include <everest/timer/timer.hpp>
#include <ocpp/v16/transaction.hpp>

namespace ocpp {
namespace v16 {
namespace {

using namespace std::chrono_literals;

constexpr std::int32_t CONNECTOR = 1;

/// The timer callback of a transaction uses the TransactionHandler, and the destructor of a timer may wait for its
/// callback. So the handler must be usable from another thread while it destroys a transaction.
class TransactionHandlerTest : public ::testing::Test {
protected:
    /// Captured by a timer callback, so it is destroyed together with the transaction that owns the timer
    class HandlerUserOnDestruction {
    public:
        explicit HandlerUserOnDestruction(TransactionHandlerTest& test) : test(test) {
        }
        HandlerUserOnDestruction(const HandlerUserOnDestruction&) = delete;
        HandlerUserOnDestruction& operator=(const HandlerUserOnDestruction&) = delete;
        ~HandlerUserOnDestruction() {
            test.access = std::async(std::launch::async,
                                     [&handler = test.handler] { handler.add_meter_value(CONNECTOR, MeterValue{}); });
            test.usable_during_destruction = test.access.wait_for(5s) == std::future_status::ready;
        }

    private:
        TransactionHandlerTest& test;
    };

    void add_transaction_with_timer() {
        auto timer = std::make_unique<everest::lib::timer::Timer>(
            &thread, [user = std::make_shared<HandlerUserOnDestruction>(*this)] {});
        add_transaction(std::move(timer));
    }

    void add_transaction(std::unique_ptr<everest::lib::timer::Timer> timer = nullptr) {
        handler.add_transaction(std::make_shared<Transaction>(-1, CONNECTOR, "session",
                                                              CiString<20>(std::string("tag")), 0.0, std::nullopt,
                                                              DateTime(), std::move(timer)));
    }

    std::future<void> access;
    std::optional<bool> usable_during_destruction; // empty while no transaction with a timer was destroyed
    everest::lib::timer::TimerThread thread;
    TransactionHandler handler{CONNECTOR};
};

TEST_F(TransactionHandlerTest, is_usable_while_an_active_transaction_is_removed) {
    add_transaction_with_timer();

    EXPECT_TRUE(handler.remove_active_transaction(CONNECTOR));

    EXPECT_EQ(usable_during_destruction, true);
    EXPECT_EQ(handler.get_transaction(CONNECTOR), nullptr);
}

TEST_F(TransactionHandlerTest, is_usable_while_an_active_transaction_is_replaced) {
    add_transaction_with_timer();

    add_transaction();

    EXPECT_EQ(usable_during_destruction, true);
    EXPECT_NE(handler.get_transaction(CONNECTOR), nullptr);
}

TEST_F(TransactionHandlerTest, is_usable_while_a_stopped_transaction_is_erased) {
    add_transaction_with_timer();
    handler.get_transaction(CONNECTOR)->set_stop_transaction_message_id("erased");
    handler.add_stopped_transaction(CONNECTOR);
    add_transaction();
    handler.get_transaction(CONNECTOR)->set_stop_transaction_message_id("kept");
    handler.add_stopped_transaction(CONNECTOR);

    handler.erase_stopped_transaction("erased");

    EXPECT_EQ(usable_during_destruction, true);
    EXPECT_EQ(handler.get_transaction("erased"), nullptr);
    EXPECT_NE(handler.get_transaction("kept"), nullptr);
}

TEST_F(TransactionHandlerTest, transaction_active_may_be_called_while_transactions_come_and_go) {
    std::atomic<bool> done{false};
    auto changes = std::async(std::launch::async, [this, &done] {
        for (int i = 0; i < 20000; ++i) {
            add_transaction();
            handler.remove_active_transaction(CONNECTOR);
        }
        done = true;
    });

    while (not done) {
        handler.transaction_active(CONNECTOR);
    }

    changes.get();
    EXPECT_FALSE(handler.transaction_active(CONNECTOR));
}

} // namespace
} // namespace v16
} // namespace ocpp
