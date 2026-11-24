// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <utils/message_handler.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

using namespace Everest;
using namespace std::chrono_literals;

namespace {

// Helper class to track execution order and timing
class ExecutionTracker {
public:
    struct Event {
        std::string topic;
        int sequence;
        std::chrono::steady_clock::time_point timestamp;
    };

    void record(const std::string& topic, int sequence) {
        std::lock_guard<std::mutex> lock(mutex_);
        events_.push_back({topic, sequence, std::chrono::steady_clock::now()});
        cv_.notify_all();
    }

    void wait_for_count(size_t count, std::chrono::milliseconds timeout = 5000ms) {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait_for(lock, timeout, [this, count] { return events_.size() >= count; });
    }

    std::vector<Event> get_events() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return events_;
    }

    size_t count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return events_.size();
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        events_.clear();
    }

private:
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::vector<Event> events_;
};

ParsedMessage create_message(const std::string& topic, const std::string& msg_type, const json& data = json{}) {
    ParsedMessage msg;
    msg.topic = topic;
    msg.data = {{"msg_type", msg_type}, {"data", data}};
    return msg;
}

ParsedMessage create_cmd_message(const std::string& topic, int sequence = 0) {
    json data = {{"sequence", sequence}};
    return create_message(topic, "Cmd", data);
}

ParsedMessage create_var_message(const std::string& topic, int sequence = 0) {
    json data = {{"data", {{"sequence", sequence}}}};
    ParsedMessage msg;
    msg.topic = topic;
    msg.data = {{"msg_type", "Var"}, {"data", data}};
    return msg;
}

ParsedMessage create_external_mqtt_message(const std::string& topic, int value = 0) {
    ParsedMessage msg;
    msg.topic = topic;
    msg.data = {{"value", value}}; // ExternalMQTT uses data directly, no msg_type wrapper
    return msg;
}

ParsedMessage create_raise_error_message(const std::string& topic, int error_code = 0) {
    json data = {{"error_code", error_code}};
    ParsedMessage msg;
    msg.topic = topic;
    msg.data = {{"msg_type", "RaiseError"}, {"data", data}};
    return msg;
}

ParsedMessage create_clear_error_message(const std::string& topic) {
    ParsedMessage msg;
    msg.topic = topic;
    msg.data = {{"msg_type", "ClearError"}, {"data", json{}}};
    return msg;
}

class MessageHandlerFixture {
public:
    MessageHandlerFixture() : handler(std::make_unique<MessageHandler>()) {
    }

    ~MessageHandlerFixture() {
        if (handler) {
            handler->stop();
        }
    }

    MessageHandler* operator->() {
        return handler.get();
    }

    MessageHandler& get() {
        return *handler;
    }

private:
    std::unique_ptr<MessageHandler> handler;
};

} // namespace

// ============================================================================
// Test: Basic Message Processing
// ============================================================================

TEST_CASE("MessageHandler processes single message", "[message_handler][basic]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;

    auto handler_func = std::make_shared<Handler>(
        [&tracker](const std::string& topic, const json& data) { tracker.record(topic, data.value("sequence", 0)); });
    auto test_handler = std::make_shared<TypedHandler>(HandlerType::Call, handler_func);

    handler->register_handler("test/topic", test_handler);

    ParsedMessage msg = create_cmd_message("test/topic", 1);
    handler->add(msg);

    tracker.wait_for_count(1);

    auto events = tracker.get_events();
    REQUIRE(events.size() == 1);
    CHECK(events[0].topic == "test/topic");
    CHECK(events[0].sequence == 1);
}

// ============================================================================
// Test: Same Topic Ordering (Core Functionality)
// ============================================================================

TEST_CASE("MessageHandler processes same topic messages in order", "[message_handler][ordering]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;
    std::atomic<bool> first_message_processing{false};
    std::atomic<bool> release_first_message{false};

    auto handler_func = std::make_shared<Handler>([&](const std::string& topic, const json& data) {
        int seq = data.value("sequence", 0);

        if (seq == 1) {
            first_message_processing = true;
            // Block first message until we release it
            while (!release_first_message) {
                std::this_thread::sleep_for(10ms);
            }
        }

        tracker.record(topic, seq);
    });
    auto test_handler = std::make_shared<TypedHandler>(HandlerType::Call, handler_func);

    handler->register_handler("test/topic", test_handler);

    // Send 3 messages to same topic
    handler->add(create_cmd_message("test/topic", 1));
    handler->add(create_cmd_message("test/topic", 2));
    handler->add(create_cmd_message("test/topic", 3));

    // Wait for first message to start processing
    while (!first_message_processing) {
        std::this_thread::sleep_for(10ms);
    }

    // Give some time for second/third messages to potentially be processed (they shouldn't be)
    std::this_thread::sleep_for(100ms);
    CHECK(tracker.count() == 0); // First message still blocked

    // Release first message
    release_first_message = true;

    // Wait for all messages
    tracker.wait_for_count(3);

    auto events = tracker.get_events();
    REQUIRE(events.size() == 3);

    // Verify order
    CHECK(events[0].sequence == 1);
    CHECK(events[1].sequence == 2);
    CHECK(events[2].sequence == 3);
}

// ============================================================================
// Test: Different Topics Concurrent Processing
// ============================================================================

TEST_CASE("MessageHandler processes different topics concurrently", "[message_handler][concurrency]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;
    std::atomic<int> concurrent_count{0};
    std::atomic<int> max_concurrent{0};
    std::mutex concurrent_mutex;

    // Handler duration must exceed the latency threshold so that the first task is still
    // running when the second task has been queued long enough to trigger scaling.
    constexpr auto HANDLER_DURATION = std::chrono::milliseconds(THREAD_POOL_SCALING_LATENCY_THRESHOLD_MS * 3);

    auto handler_func = std::make_shared<Handler>([&](const std::string& topic, const json& data) {
        {
            std::lock_guard<std::mutex> lock(concurrent_mutex);
            concurrent_count++;
            if (concurrent_count > max_concurrent) {
                max_concurrent = concurrent_count.load();
            }
        }

        tracker.record(topic, data.value("sequence", 0));
        std::this_thread::sleep_for(HANDLER_DURATION);

        {
            std::lock_guard<std::mutex> lock(concurrent_mutex);
            concurrent_count--;
        }
    });
    auto test_handler = std::make_shared<TypedHandler>(HandlerType::Call, handler_func);

    handler->register_handler("topic/1", test_handler);
    handler->register_handler("topic/2", test_handler);
    handler->register_handler("topic/3", test_handler);

    // The pool starts with a single thread and uses LatencyScaling: it spawns a new thread
    // only when a queued task has been waiting longer than THREAD_POOL_SCALING_LATENCY_THRESHOLD_MS.
    //
    // Sequence to trigger scaling reliably:
    //  1. topic/1 submitted → single worker picks it up immediately (queue is empty)
    //  2. topic/2 submitted → queues up (worker is busy with topic/1)
    //  3. Sleep past the latency threshold → topic/2's wait time exceeds the threshold
    //  4. topic/3 submitted → queue size becomes 2 and oldest task (topic/2) has waited
    //     beyond the threshold → scaling fires, worker 2 is spawned → topic/1 and topic/2
    //     now run concurrently
    handler->add(create_cmd_message("topic/1", 1));
    handler->add(create_cmd_message("topic/2", 2));

    std::this_thread::sleep_for(std::chrono::milliseconds(THREAD_POOL_SCALING_LATENCY_THRESHOLD_MS + 10));

    handler->add(create_cmd_message("topic/3", 3));

    tracker.wait_for_count(3);

    INFO("max_concurrent was " << max_concurrent.load());
    CHECK(max_concurrent.load() > 1);
}

// ============================================================================
// Test: Multiple Topics with Queuing
// ============================================================================

TEST_CASE("MessageHandler handles multiple topics with queuing", "[message_handler][queuing]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;
    std::atomic<bool> block_topic1{true};
    std::atomic<bool> block_topic2{true};

    auto handler_func = std::make_shared<Handler>([&](const std::string& topic, const json& data) {
        int seq = data.value("sequence", 0);

        if (topic == "topic/1" && seq == 1) {
            while (block_topic1) {
                std::this_thread::sleep_for(10ms);
            }
        } else if (topic == "topic/2" && seq == 1) {
            while (block_topic2) {
                std::this_thread::sleep_for(10ms);
            }
        }

        tracker.record(topic, seq);
    });
    auto test_handler = std::make_shared<TypedHandler>(HandlerType::Call, handler_func);

    handler->register_handler("topic/1", test_handler);
    handler->register_handler("topic/2", test_handler);

    // Queue multiple messages for each topic
    handler->add(create_cmd_message("topic/1", 1));
    handler->add(create_cmd_message("topic/1", 2));
    handler->add(create_cmd_message("topic/1", 3));
    handler->add(create_cmd_message("topic/2", 1));
    handler->add(create_cmd_message("topic/2", 2));
    handler->add(create_cmd_message("topic/2", 3));

    std::this_thread::sleep_for(100ms);

    // Release topic/1
    block_topic1 = false;
    tracker.wait_for_count(3);

    // Topic 1 should be complete, topic 2 still blocked
    auto events = tracker.get_events();
    for (const auto& event : events) {
        CHECK(event.topic == "topic/1");
    }

    // Release topic/2
    block_topic2 = false;
    tracker.wait_for_count(6);

    events = tracker.get_events();
    REQUIRE(events.size() == 6);

    // Verify ordering per topic
    std::vector<int> topic1_seqs;
    std::vector<int> topic2_seqs;

    for (const auto& event : events) {
        if (event.topic == "topic/1") {
            topic1_seqs.push_back(event.sequence);
        } else {
            // "topic/2"
            topic2_seqs.push_back(event.sequence);
        }
    }

    CHECK(topic1_seqs == std::vector<int>({1, 2, 3}));
    CHECK(topic2_seqs == std::vector<int>({1, 2, 3}));
}

// ============================================================================
// Test: High Load Stress Test
// ============================================================================

TEST_CASE("MessageHandler handles high load", "[message_handler][stress]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;
    constexpr int TOPICS_COUNT = 5;
    constexpr int MESSAGES_PER_TOPIC = 20;

    auto handler_func = std::make_shared<Handler>([&](const std::string& topic, const json& data) {
        // Simulate variable processing time
        std::this_thread::sleep_for(std::chrono::milliseconds(1 + (rand() % 5)));
        tracker.record(topic, data.value("sequence", 0));
    });
    auto test_handler = std::make_shared<TypedHandler>(HandlerType::Call, handler_func);

    // Register handlers for all topics
    for (int t = 0; t < TOPICS_COUNT; ++t) {
        std::string topic = "topic/" + std::to_string(t);
        handler->register_handler(topic, test_handler);
    }

    // Send messages
    for (int t = 0; t < TOPICS_COUNT; ++t) {
        for (int m = 0; m < MESSAGES_PER_TOPIC; ++m) {
            std::string topic = "topic/" + std::to_string(t);
            handler->add(create_cmd_message(topic, m));
        }
    }

    tracker.wait_for_count(TOPICS_COUNT * MESSAGES_PER_TOPIC, 10s);

    auto events = tracker.get_events();
    REQUIRE(events.size() == TOPICS_COUNT * MESSAGES_PER_TOPIC);

    // Verify ordering per topic
    std::map<std::string, std::vector<int>> sequences_by_topic;
    for (const auto& event : events) {
        sequences_by_topic[event.topic].push_back(event.sequence);
    }

    for (const auto& [topic, sequences] : sequences_by_topic) {
        INFO("Checking topic: " << topic);
        REQUIRE(sequences.size() == MESSAGES_PER_TOPIC);

        // Verify ascending order
        for (size_t i = 0; i < sequences.size(); ++i) {
            INFO("Position: " << i);
            CHECK(sequences[i] == static_cast<int>(i));
        }
    }
}

// ============================================================================
// Test: Pending Queue Cleanup
// ============================================================================

TEST_CASE("MessageHandler cleans up pending queues", "[message_handler][cleanup]") {
    // This test verifies that empty queues are removed from pending_operation_messages_by_topic
    // We can't directly access the internal state, but we can verify behavior is consistent

    MessageHandlerFixture handler;
    ExecutionTracker tracker;
    std::atomic<bool> block{true};

    auto handler_func = std::make_shared<Handler>([&](const std::string& topic, const json& data) {
        int seq = data.value("sequence", 0);
        if (seq == 1) {
            while (block) {
                std::this_thread::sleep_for(10ms);
            }
        }
        tracker.record(topic, seq);
    });
    auto test_handler = std::make_shared<TypedHandler>(HandlerType::Call, handler_func);

    handler->register_handler("test/topic", test_handler);

    // Queue messages
    handler->add(create_cmd_message("test/topic", 1));
    handler->add(create_cmd_message("test/topic", 2));

    std::this_thread::sleep_for(100ms);

    // Release and process all
    block = false;
    tracker.wait_for_count(2);

    // Send another message - if cleanup didn't happen, behavior might be different
    handler->add(create_cmd_message("test/topic", 3));
    tracker.wait_for_count(3);

    auto events = tracker.get_events();
    CHECK(events.size() == 3);
    CHECK(events[2].sequence == 3);
}

// ============================================================================
// Test: Result Message Processing (different queue)
// ============================================================================

TEST_CASE("MessageHandler processes result messages separately", "[message_handler][result]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;

    auto handler_func = std::make_shared<Handler>(
        [&](const std::string& topic, const json& data) { tracker.record(topic, data.value("sequence", 0)); });
    auto result_handler =
        std::make_shared<TypedHandler>("test-handler", "test-id-123", HandlerType::Result, handler_func);

    handler->register_handler("", result_handler);

    ParsedMessage msg;
    msg.topic = "test/result";
    msg.data = {{"msg_type", "CmdResult"}, {"data", {{"data", {{"id", "test-id-123"}, {"sequence", 42}}}}}};

    handler->add(msg);

    tracker.wait_for_count(1);

    auto events = tracker.get_events();
    REQUIRE(events.size() == 1);
    CHECK(events[0].sequence == 42);
}

// ============================================================================
// Test: Shutdown with Pending Messages
// ============================================================================

TEST_CASE("MessageHandler shuts down gracefully with pending messages", "[message_handler][shutdown]") {
    ExecutionTracker tracker;
    std::promise<void> first_started;
    std::promise<void> later_topic_ran;
    std::promise<void> release_first;
    auto first_released = release_first.get_future().share();
    std::once_flag released_once;
    bool first_started_in_time = false;
    bool rest_parked_in_time = false;
    std::atomic<bool> released_in_time{false};

    {
        MessageHandlerFixture handler;

        auto handler_func = std::make_shared<Handler>([&](const std::string& topic, const json& data) {
            const auto sequence = data.value("sequence", 0);
            if (sequence == 1) {
                first_started.set_value();
                released_in_time = first_released.wait_for(5s) == std::future_status::ready;
            }
            tracker.record(topic, sequence);
        });
        auto test_handler = std::make_shared<TypedHandler>(HandlerType::Call, handler_func);

        handler->register_handler("test/topic", test_handler);
        handler->register_handler(
            "later/topic", std::make_shared<TypedHandler>(
                               HandlerType::Call, std::make_shared<Handler>([&](const std::string&, const json&) {
                                   later_topic_ran.set_value();
                               })));

        handler->add(create_cmd_message("test/topic", 1));
        handler->add(create_cmd_message("test/topic", 2));
        handler->add(create_cmd_message("test/topic", 3));
        handler->add(create_cmd_message("test/topic", 4));
        handler->add(create_cmd_message("test/topic", 5));
        handler->add(create_cmd_message("later/topic"));

        first_started_in_time = first_started.get_future().wait_for(5s) == std::future_status::ready;
        rest_parked_in_time = later_topic_ran.get_future().wait_for(5s) == std::future_status::ready;

        auto stop_then_release_first = [&] {
            handler->stop();
            std::call_once(released_once, [&] { release_first.set_value(); });
        };
        std::thread first_stopper(stop_then_release_first);
        std::thread second_stopper(stop_then_release_first);
        first_stopper.join();
        second_stopper.join();
    }

    REQUIRE(first_started_in_time);
    REQUIRE(rest_parked_in_time);
    REQUIRE(released_in_time);
    CHECK(tracker.count() == 1);
}

// ============================================================================
// Test: Thread Safety - Concurrent Adds
// ============================================================================

TEST_CASE("MessageHandler handles concurrent message addition", "[message_handler][thread_safety]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;

    auto handler_func = std::make_shared<Handler>(
        [&](const std::string& topic, const json& data) { tracker.record(topic, data.value("sequence", 0)); });
    auto test_handler = std::make_shared<TypedHandler>(HandlerType::Call, handler_func);

    handler->register_handler("topic/1", test_handler);
    handler->register_handler("topic/2", test_handler);

    constexpr int THREADS = 4;
    constexpr int MESSAGES_PER_THREAD = 25;

    std::vector<std::thread> threads;
    for (int t = 0; t < THREADS; ++t) {
        threads.emplace_back([&handler, t]() {
            std::string topic = (t % 2 == 0) ? "topic/1" : "topic/2";
            for (int m = 0; m < MESSAGES_PER_THREAD; ++m) {
                handler->add(create_cmd_message(topic, t * 1000 + m));
                std::this_thread::sleep_for(1ms);
            }
        });
    }

    for (auto& thread : threads) {
        thread.join();
    }

    tracker.wait_for_count(THREADS * MESSAGES_PER_THREAD, 10s);

    auto events = tracker.get_events();
    CHECK(events.size() == THREADS * MESSAGES_PER_THREAD);
}

// ============================================================================
// Test: Var Message Processing
// ============================================================================

TEST_CASE("MessageHandler processes Var messages", "[message_handler][var]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;

    auto handler_func = std::make_shared<Handler>(
        [&](const std::string& topic, const json& data) { tracker.record(topic, data.value("sequence", 0)); });
    auto test_handler = std::make_shared<TypedHandler>(HandlerType::SubscribeVar, handler_func);

    handler->register_handler("module/impl/var_name", test_handler);

    // Create Var message
    ParsedMessage msg;
    msg.topic = "module/impl/var_name";
    msg.data = {{"msg_type", "Var"}, {"data", {{"data", {{"sequence", 42}}}}}};

    handler->add(msg);

    tracker.wait_for_count(1);

    auto events = tracker.get_events();
    REQUIRE(events.size() == 1);
    CHECK(events[0].topic == "module/impl/var_name");
    CHECK(events[0].sequence == 42);
}

TEST_CASE("MessageHandler processes multiple Var messages on same topic in order", "[message_handler][var][ordering]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;
    std::atomic<bool> first_var_processing{false};
    std::atomic<bool> release_first_var{false};

    auto handler_func = std::make_shared<Handler>([&](const std::string& topic, const json& data) {
        int seq = data.value("sequence", 0);

        if (seq == 1) {
            first_var_processing = true;
            while (!release_first_var) {
                std::this_thread::sleep_for(10ms);
            }
        }

        tracker.record(topic, seq);
    });
    auto test_handler = std::make_shared<TypedHandler>(HandlerType::SubscribeVar, handler_func);

    handler->register_handler("module/impl/var_name", test_handler);

    // Send 3 var messages to same topic
    for (int i = 1; i <= 3; ++i) {
        ParsedMessage msg;
        msg.topic = "module/impl/var_name";
        msg.data = {{"msg_type", "Var"}, {"data", {{"data", {{"sequence", i}}}}}};
        handler->add(msg);
    }

    // Wait for first message to start processing
    while (!first_var_processing) {
        std::this_thread::sleep_for(10ms);
    }

    // Give time for potential out-of-order processing (shouldn't happen)
    std::this_thread::sleep_for(100ms);
    CHECK(tracker.count() == 0); // First message still blocked

    // Release first message
    release_first_var = true;

    // Wait for all messages
    tracker.wait_for_count(3);

    auto events = tracker.get_events();
    REQUIRE(events.size() == 3);

    // Verify order
    CHECK(events[0].sequence == 1);
    CHECK(events[1].sequence == 2);
    CHECK(events[2].sequence == 3);
}

TEST_CASE("MessageHandler handles multiple Var subscribers to same topic", "[message_handler][var]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker1;
    ExecutionTracker tracker2;

    auto handler_func1 = std::make_shared<Handler>(
        [&](const std::string& topic, const json& data) { tracker1.record(topic, data.value("sequence", 0)); });
    auto test_handler1 = std::make_shared<TypedHandler>(HandlerType::SubscribeVar, handler_func1);

    auto handler_func2 = std::make_shared<Handler>(
        [&](const std::string& topic, const json& data) { tracker2.record(topic, data.value("sequence", 0)); });
    auto test_handler2 = std::make_shared<TypedHandler>(HandlerType::SubscribeVar, handler_func2);

    handler->register_handler("module/impl/var_name", test_handler1);
    handler->register_handler("module/impl/var_name", test_handler2);

    ParsedMessage msg;
    msg.topic = "module/impl/var_name";
    msg.data = {{"msg_type", "Var"}, {"data", {{"data", {{"sequence", 99}}}}}};

    handler->add(msg);

    tracker1.wait_for_count(1);
    tracker2.wait_for_count(1);

    auto events1 = tracker1.get_events();
    auto events2 = tracker2.get_events();

    REQUIRE(events1.size() == 1);
    REQUIRE(events2.size() == 1);
    CHECK(events1[0].sequence == 99);
    CHECK(events2[0].sequence == 99);
}

// ============================================================================
// Test: ExternalMQTT Message Processing
// ============================================================================

TEST_CASE("MessageHandler processes ExternalMQTT messages", "[message_handler][external_mqtt]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;

    auto handler_func = std::make_shared<Handler>([&](const std::string& topic, const json& data) {
        // ExternalMQTT passes data directly, not nested
        tracker.record(topic, data.value("value", 0));
    });
    auto test_handler = std::make_shared<TypedHandler>(HandlerType::ExternalMQTT, handler_func);

    handler->register_handler("external/topic/+", test_handler);

    ParsedMessage msg;
    msg.topic = "external/topic/sensor1";
    msg.data = {{"value", 123}}; // ExternalMQTT uses data directly, no msg_type

    handler->add(msg);

    tracker.wait_for_count(1);

    auto events = tracker.get_events();
    REQUIRE(events.size() == 1);
    CHECK(events[0].topic == "external/topic/sensor1");
    CHECK(events[0].sequence == 123);
}

TEST_CASE("MessageHandler delivers an ExternalMQTT payload that is not valid UTF-8",
          "[message_handler][external_mqtt]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;

    auto handler_func = std::make_shared<Handler>(
        [&](const std::string& topic, const json& data) { tracker.record(topic, data.is_string() ? 1 : 0); });
    handler->register_handler("external/topic",
                              std::make_shared<TypedHandler>(HandlerType::ExternalMQTT, handler_func));

    ParsedMessage msg;
    msg.topic = "external/topic";
    msg.data = std::string("\xff\xfe");

    CHECK_NOTHROW(handler->add(msg));

    tracker.wait_for_count(1);

    auto events = tracker.get_events();
    REQUIRE(events.size() == 1);
    CHECK(events[0].sequence == 1);
}

TEST_CASE("MessageHandler handles ExternalMQTT with wildcard topics", "[message_handler][external_mqtt]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;

    auto handler_func = std::make_shared<Handler>(
        [&](const std::string& topic, const json& data) { tracker.record(topic, data.value("value", 0)); });
    auto test_handler = std::make_shared<TypedHandler>(HandlerType::ExternalMQTT, handler_func);

    // Register with wildcard
    handler->register_handler("sensors/#", test_handler);

    // Send messages to different sub-topics
    for (int i = 1; i <= 3; ++i) {
        ParsedMessage msg;
        msg.topic = "sensors/floor" + std::to_string(i) + "/temp";
        msg.data = {{"value", i * 10}}; // ExternalMQTT uses data directly
        handler->add(msg);
    }

    tracker.wait_for_count(3);

    auto events = tracker.get_events();
    REQUIRE(events.size() == 3);

    // Verify all different topics were received
    std::set<std::string> topics;
    for (const auto& event : events) {
        topics.insert(event.topic);
    }
    CHECK(topics.size() == 3);
}

// ============================================================================
// Test: Error Message Processing
// ============================================================================

TEST_CASE("MessageHandler processes RaiseError messages", "[message_handler][error]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;

    auto handler_func = std::make_shared<Handler>(
        [&](const std::string& topic, const json& data) { tracker.record(topic, data.value("error_code", 0)); });
    auto test_handler = std::make_shared<TypedHandler>(HandlerType::SubscribeError, handler_func);

    handler->register_handler("module/impl/error/#", test_handler);

    ParsedMessage msg;
    msg.topic = "module/impl/error/critical";
    msg.data = {{"msg_type", "RaiseError"}, {"data", {{"error_code", 500}}}};

    handler->add(msg);

    tracker.wait_for_count(1);

    auto events = tracker.get_events();
    REQUIRE(events.size() == 1);
    CHECK(events[0].sequence == 500);
}

TEST_CASE("MessageHandler processes ClearError messages", "[message_handler][error]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;

    auto handler_func =
        std::make_shared<Handler>([&](const std::string& topic, const json& data) { tracker.record(topic, 0); });
    auto test_handler = std::make_shared<TypedHandler>(HandlerType::SubscribeError, handler_func);

    handler->register_handler("module/impl/error/#", test_handler);

    ParsedMessage msg;
    msg.topic = "module/impl/error/critical";
    msg.data = {{"msg_type", "ClearError"}, {"data", json{}}};

    handler->add(msg);

    tracker.wait_for_count(1);

    auto events = tracker.get_events();
    CHECK(events.size() == 1);
}

// ============================================================================
// Test: ConfigurationRequest Message Processing
// ============================================================================

TEST_CASE("MessageHandler processes ConfigurationRequest messages", "[message_handler][config]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;

    auto handler_func =
        std::make_shared<Handler>([&](const std::string& topic, const json& data) { tracker.record(topic, 1); });
    auto test_handler = std::make_shared<TypedHandler>(HandlerType::ConfigurationRequest, handler_func);

    handler->register_handler("config/request", test_handler);

    ParsedMessage msg;
    msg.topic = "config/request";
    msg.data = {{"msg_type", "ConfigurationRequest"}, {"data", json{}}};

    handler->add(msg);

    tracker.wait_for_count(1);

    auto events = tracker.get_events();
    CHECK(events.size() == 1);
}

// ============================================================================
// Test: Mixed Message Types
// ============================================================================

TEST_CASE("MessageHandler handles mixed message types concurrently", "[message_handler][mixed]") {
    MessageHandlerFixture handler;
    ExecutionTracker cmd_tracker;
    ExecutionTracker var_tracker;
    ExecutionTracker ext_tracker;

    auto cmd_handler_func = std::make_shared<Handler>(
        [&](const std::string& topic, const json& data) { cmd_tracker.record(topic, data.value("sequence", 0)); });
    auto cmd_handler = std::make_shared<TypedHandler>(HandlerType::Call, cmd_handler_func);

    auto var_handler_func = std::make_shared<Handler>(
        [&](const std::string& topic, const json& data) { var_tracker.record(topic, data.value("sequence", 0)); });
    auto var_handler = std::make_shared<TypedHandler>(HandlerType::SubscribeVar, var_handler_func);

    auto ext_handler_func = std::make_shared<Handler>(
        [&](const std::string& topic, const json& data) { ext_tracker.record(topic, data.value("sequence", 0)); });
    auto ext_handler = std::make_shared<TypedHandler>(HandlerType::ExternalMQTT, ext_handler_func);

    handler->register_handler("cmd/topic", cmd_handler);
    handler->register_handler("var/topic", var_handler);
    handler->register_handler("ext/topic", ext_handler);

    // Send mixed message types
    ParsedMessage cmd_msg = create_cmd_message("cmd/topic", 1);

    ParsedMessage var_msg;
    var_msg.topic = "var/topic";
    var_msg.data = {{"msg_type", "Var"}, {"data", {{"data", {{"sequence", 2}}}}}};

    ParsedMessage ext_msg;
    ext_msg.topic = "ext/topic";
    ext_msg.data = {{"sequence", 3}}; // ExternalMQTT uses data directly

    handler->add(cmd_msg);
    handler->add(var_msg);
    handler->add(ext_msg);

    cmd_tracker.wait_for_count(1);
    var_tracker.wait_for_count(1);
    ext_tracker.wait_for_count(1);

    CHECK(cmd_tracker.get_events().size() == 1);
    CHECK(var_tracker.get_events().size() == 1);
    CHECK(ext_tracker.get_events().size() == 1);
}

TEST_CASE("MessageHandler: GlobalReady arrives before register_handler") {
    auto handler = std::make_unique<MessageHandler>();

    ExecutionTracker tracker;
    bool handler_called = false;

    // Send GlobalReady BEFORE registering the handler (critical race condition)
    ParsedMessage ready_msg;
    ready_msg.topic = "global";
    ready_msg.data = {{"msg_type", "GlobalReady"}, {"data", {{"ready_data", true}}}};
    handler->add(ready_msg);

    // Give the ready_thread a moment to execute (it should find no handler registered)
    std::this_thread::sleep_for(100ms);

    // Now register the handler - too late, the ready_thread has already exited
    auto ready_handler_func = std::make_shared<Handler>([&](const std::string& topic, const json& data) {
        handler_called = true;
        tracker.record(topic, 1);
    });
    auto ready_handler = std::make_shared<TypedHandler>(HandlerType::GlobalReady, ready_handler_func);
    handler->register_handler("global", ready_handler);

    // Wait briefly to ensure no deferred execution
    std::this_thread::sleep_for(100ms);

    // Handler should NOT have been called since it was registered after the message arrived
    CHECK(handler_called == false);
    CHECK(tracker.count() == 0);

    handler->stop();
}

TEST_CASE("MessageHandler: Per-topic mutual exclusion (at most one in-flight per topic)") {
    auto handler = std::make_unique<MessageHandler>();

    // Track concurrent execution for each topic
    std::map<std::string, std::atomic<int>> in_flight_count;
    std::map<std::string, int> max_concurrent;
    std::mutex concurrent_mutex;

    ExecutionTracker tracker;

    auto create_blocking_handler = [&](const std::string& topic) {
        auto handler_func = std::make_shared<Handler>([&, topic](const std::string& msg_topic, const json& data) {
            // Increment in-flight count for this topic
            in_flight_count[topic]++;
            int current = in_flight_count[topic];

            // Record the start of execution
            tracker.record(msg_topic, data.value("sequence", 0));

            {
                std::lock_guard<std::mutex> lock(concurrent_mutex);
                max_concurrent[topic] = std::max(max_concurrent[topic], current);
            }

            // Simulate work with a delay
            std::this_thread::sleep_for(50ms);

            // Decrement in-flight count
            in_flight_count[topic]--;
        });
        return std::make_shared<TypedHandler>(HandlerType::SubscribeVar, handler_func);
    };

    // Register handlers for multiple topics
    handler->register_handler("topic/A", create_blocking_handler("topic/A"));
    handler->register_handler("topic/B", create_blocking_handler("topic/B"));

    // Send 3 messages for topic A (should be queued, not concurrent)
    for (int i = 1; i <= 3; ++i) {
        ParsedMessage msg = create_var_message("topic/A", i);
        handler->add(msg);
    }

    // Send 3 messages for topic B (should also not be concurrent with each other)
    for (int i = 1; i <= 3; ++i) {
        ParsedMessage msg = create_var_message("topic/B", i);
        handler->add(msg);
    }

    // Wait for all messages to be processed
    tracker.wait_for_count(6, 10000ms);

    // Verify both topics processed all 3 messages
    auto events = tracker.get_events();
    std::map<std::string, int> processed_count;
    for (const auto& event : events) {
        processed_count[event.topic]++;
    }

    CHECK(processed_count["topic/A"] == 3);
    CHECK(processed_count["topic/B"] == 3);

    // Verify at most 1 message in-flight per topic at any time
    CHECK(max_concurrent["topic/A"] <= 1);
    CHECK(max_concurrent["topic/B"] <= 1);

    // Verify ordering is preserved within each topic
    int last_seq_A = 0;
    int last_seq_B = 0;
    for (const auto& event : events) {
        if (event.topic == "topic/A") {
            CHECK(event.sequence > last_seq_A);
            last_seq_A = event.sequence;
        } else if (event.topic == "topic/B") {
            CHECK(event.sequence > last_seq_B);
            last_seq_B = event.sequence;
        }
    }

    handler->stop();
}

// ============================================================================
// Test: Malformed messages are dropped without stopping message processing
// ============================================================================

TEST_CASE("MessageHandler drops messages with unknown msg_type", "[message_handler][malformed]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;

    auto handler_func = std::make_shared<Handler>(
        [&](const std::string& topic, const json& data) { tracker.record(topic, data.value("sequence", 0)); });
    handler->register_handler("test/topic", std::make_shared<TypedHandler>(HandlerType::Call, handler_func));

    CHECK_NOTHROW(handler->add(create_message("test/topic", "NoSuchType", {{"sequence", 1}})));
    handler->add(create_cmd_message("test/topic", 2));

    tracker.wait_for_count(1);
    std::this_thread::sleep_for(50ms);

    auto events = tracker.get_events();
    REQUIRE(events.size() == 1);
    CHECK(events[0].sequence == 2);
}

TEST_CASE("MessageHandler drops Var messages without data", "[message_handler][malformed]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;

    auto handler_func = std::make_shared<Handler>(
        [&](const std::string& topic, const json& data) { tracker.record(topic, data.value("sequence", 0)); });
    handler->register_handler("module/impl/var_name",
                              std::make_shared<TypedHandler>(HandlerType::SubscribeVar, handler_func));

    ParsedMessage missing_data;
    missing_data.topic = "module/impl/var_name";
    missing_data.data = {{"msg_type", "Var"}};
    handler->add(missing_data);
    handler->add(create_message("module/impl/var_name", "Var", "not an object"));
    handler->add(create_var_message("module/impl/var_name", 3));

    tracker.wait_for_count(1);
    std::this_thread::sleep_for(50ms);

    auto events = tracker.get_events();
    REQUIRE(events.size() == 1);
    CHECK(events[0].sequence == 3);
}

TEST_CASE("MessageHandler drops CmdResult messages without id", "[message_handler][malformed]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;

    auto handler_func = std::make_shared<Handler>(
        [&](const std::string& topic, const json& data) { tracker.record(topic, data.value("sequence", 0)); });
    handler->register_handler(
        "", std::make_shared<TypedHandler>("test-handler", "test-id-123", HandlerType::Result, handler_func));

    for (const json& malformed : {json{{"msg_type", "CmdResult"}}, json{{"msg_type", "CmdResult"}, {"data", "x"}},
                                  json{{"msg_type", "CmdResult"}, {"data", {{"data", "x"}}}},
                                  json{{"msg_type", "CmdResult"}, {"data", {{"data", {{"id", 5}}}}}}}) {
        ParsedMessage msg;
        msg.topic = "test/result";
        msg.data = malformed;
        handler->add(msg);
    }

    ParsedMessage valid;
    valid.topic = "test/result";
    valid.data = {{"msg_type", "CmdResult"}, {"data", {{"data", {{"id", "test-id-123"}, {"sequence", 42}}}}}};
    handler->add(valid);

    tracker.wait_for_count(1);

    auto events = tracker.get_events();
    REQUIRE(events.size() == 1);
    CHECK(events[0].sequence == 42);
}

TEST_CASE("MessageHandler drops ConfigurationResponse messages without data", "[message_handler][malformed]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;

    auto handler_func = std::make_shared<Handler>(
        [&](const std::string& topic, const json& data) { tracker.record(topic, data.value("sequence", 0)); });
    handler->register_handler("test/config/response",
                              std::make_shared<TypedHandler>(HandlerType::ConfigurationResponse, handler_func));

    ParsedMessage missing_data;
    missing_data.topic = "test/config/response";
    missing_data.data = {{"msg_type", "ConfigurationResponse"}};
    handler->add(missing_data);
    handler->add(create_message("test/config/response", "ConfigurationResponse", {{"sequence", 7}}));

    tracker.wait_for_count(1);
    std::this_thread::sleep_for(50ms);

    auto events = tracker.get_events();
    REQUIRE(events.size() == 1);
    CHECK(events[0].sequence == 7);
}

TEST_CASE("MessageHandler drops GlobalReady messages without data", "[message_handler][malformed]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;

    auto handler_func = std::make_shared<Handler>(
        [&](const std::string& topic, const json& data) { tracker.record(topic, data.value("sequence", 0)); });
    handler->register_handler("global", std::make_shared<TypedHandler>(HandlerType::GlobalReady, handler_func));

    ParsedMessage missing_data;
    missing_data.topic = "global";
    missing_data.data = {{"msg_type", "GlobalReady"}};
    CHECK_NOTHROW(handler->add(missing_data));
    handler->add(create_message("global", "GlobalReady", {{"sequence", 1}}));

    tracker.wait_for_count(1);
    std::this_thread::sleep_for(50ms);

    auto events = tracker.get_events();
    REQUIRE(events.size() == 1);
    CHECK(events[0].sequence == 1);
}

// ============================================================================
// Test: ConfigurationResponse handlers and unregistering
// ============================================================================

namespace {

std::shared_ptr<TypedHandler> make_tracking_handler(HandlerType type, ExecutionTracker& tracker) {
    auto handler_func = std::make_shared<Handler>(
        [&tracker](const std::string& topic, const json& data) { tracker.record(topic, data.value("sequence", 0)); });
    return std::make_shared<TypedHandler>(type, handler_func);
}

// The result worker processes messages in order, so once the sentinel response arrived all earlier ones were handled.
void wait_for_config_responses(MessageHandlerFixture& handler, ExecutionTracker& sentinel_tracker) {
    handler->register_handler("sentinel/response",
                              make_tracking_handler(HandlerType::ConfigurationResponse, sentinel_tracker));
    handler->add(create_message("sentinel/response", "ConfigurationResponse", {{"sequence", 0}}));
    sentinel_tracker.wait_for_count(1);
    REQUIRE(sentinel_tracker.count() == 1);
}

} // namespace

TEST_CASE("MessageHandler delivers ConfigurationResponse only to the handler of its topic",
          "[message_handler][config_response]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;
    ExecutionTracker sentinel;

    handler->register_handler("a/response", make_tracking_handler(HandlerType::ConfigurationResponse, tracker));

    handler->add(create_message("b/response", "ConfigurationResponse", {{"sequence", 1}}));
    handler->add(create_message("a/response", "ConfigurationResponse", {{"sequence", 2}}));
    wait_for_config_responses(handler, sentinel);

    auto events = tracker.get_events();
    REQUIRE(events.size() == 1);
    CHECK(events[0].topic == "a/response");
    CHECK(events[0].sequence == 2);
}

TEST_CASE("MessageHandler consumes a ConfigurationResponse handler with the first response",
          "[message_handler][config_response]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;
    ExecutionTracker sentinel;

    handler->register_handler("a/response", make_tracking_handler(HandlerType::ConfigurationResponse, tracker));

    handler->add(create_message("a/response", "ConfigurationResponse", {{"sequence", 1}}));
    handler->add(create_message("a/response", "ConfigurationResponse", {{"sequence", 2}}));
    wait_for_config_responses(handler, sentinel);

    auto events = tracker.get_events();
    REQUIRE(events.size() == 1);
    CHECK(events[0].sequence == 1);
}

TEST_CASE("MessageHandler does not call an unregistered ConfigurationResponse handler",
          "[message_handler][config_response][unregister]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;
    ExecutionTracker sentinel;

    const auto config_handler = make_tracking_handler(HandlerType::ConfigurationResponse, tracker);
    handler->register_handler("a/response", config_handler);
    handler->unregister_handler("a/response", config_handler);

    handler->add(create_message("a/response", "ConfigurationResponse", {{"sequence", 1}}));
    wait_for_config_responses(handler, sentinel);

    CHECK(tracker.count() == 0);
}

TEST_CASE("MessageHandler keeps a newer handler when unregistering a replaced one",
          "[message_handler][config_response][unregister]") {
    MessageHandlerFixture handler;
    ExecutionTracker old_tracker;
    ExecutionTracker new_tracker;
    ExecutionTracker sentinel;

    const auto old_handler = make_tracking_handler(HandlerType::ConfigurationResponse, old_tracker);
    handler->register_handler("a/response", old_handler);
    handler->register_handler("a/response", make_tracking_handler(HandlerType::ConfigurationResponse, new_tracker));
    handler->unregister_handler("a/response", old_handler);

    handler->add(create_message("a/response", "ConfigurationResponse", {{"sequence", 1}}));
    wait_for_config_responses(handler, sentinel);

    CHECK(old_tracker.count() == 0);
    CHECK(new_tracker.count() == 1);
}

namespace {

std::shared_ptr<TypedHandler> make_tracking_config_response_handler(const std::string& id, ExecutionTracker& tracker) {
    auto handler_func = std::make_shared<Handler>(
        [&tracker](const std::string& topic, const json& data) { tracker.record(topic, data.value("sequence", 0)); });
    return std::make_shared<TypedHandler>("a/response", id, HandlerType::ConfigurationResponse, handler_func);
}

} // namespace

TEST_CASE("MessageHandler delivers ConfigurationResponse to the handler of its request id",
          "[message_handler][config_response]") {
    MessageHandlerFixture handler;
    ExecutionTracker first;
    ExecutionTracker second;
    ExecutionTracker sentinel;

    handler->register_handler("a/response", make_tracking_config_response_handler("id-1", first));
    handler->register_handler("a/response", make_tracking_config_response_handler("id-2", second));

    handler->add(create_message("a/response", "ConfigurationResponse", {{"id", "id-2"}, {"sequence", 2}}));
    handler->add(create_message("a/response", "ConfigurationResponse", {{"id", "id-1"}, {"sequence", 1}}));
    wait_for_config_responses(handler, sentinel);

    REQUIRE(first.count() == 1);
    CHECK(first.get_events()[0].sequence == 1);
    REQUIRE(second.count() == 1);
    CHECK(second.get_events()[0].sequence == 2);
}

TEST_CASE("MessageHandler drops a ConfigurationResponse whose request id is not pending",
          "[message_handler][config_response]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;
    ExecutionTracker sentinel;

    handler->register_handler("a/response", make_tracking_config_response_handler("id-2", tracker));

    // A late response to an earlier request that already timed out
    handler->add(create_message("a/response", "ConfigurationResponse", {{"id", "id-1"}, {"sequence", 1}}));
    handler->add(create_message("a/response", "ConfigurationResponse", {{"id", "id-2"}, {"sequence", 2}}));
    wait_for_config_responses(handler, sentinel);

    REQUIRE(tracker.count() == 1);
    CHECK(tracker.get_events()[0].sequence == 2);
}

TEST_CASE("MessageHandler delivers a message with an id member to the reader of its topic",
          "[message_handler][config_response]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;
    ExecutionTracker sentinel;

    handler->register_handler("a/names", make_tracking_handler(HandlerType::ConfigurationResponse, tracker));

    // A topic read without request carries arbitrary data, such as the module names with a module called "id"
    handler->add(create_message("a/names", "ConfigurationResponse", {{"id", "SomeModule"}, {"sequence", 1}}));
    wait_for_config_responses(handler, sentinel);

    REQUIRE(tracker.count() == 1);
    CHECK(tracker.get_events()[0].sequence == 1);
}

TEST_CASE("MessageHandler does not call an unregistered ConfigurationResponse handler with id",
          "[message_handler][config_response][unregister]") {
    MessageHandlerFixture handler;
    ExecutionTracker tracker;
    ExecutionTracker sentinel;

    const auto config_handler = make_tracking_config_response_handler("id-1", tracker);
    handler->register_handler("a/response", config_handler);
    handler->unregister_handler("a/response", config_handler);

    handler->add(create_message("a/response", "ConfigurationResponse", {{"id", "id-1"}, {"sequence", 1}}));
    handler->add(create_message("a/response", "ConfigurationResponse", {{"sequence", 2}}));
    wait_for_config_responses(handler, sentinel);

    CHECK(tracker.count() == 0);
}

TEST_CASE("MessageHandler removes only the unregistered handler from a shared topic", "[message_handler][unregister]") {
    MessageHandlerFixture handler;
    ExecutionTracker removed_tracker;
    ExecutionTracker kept_tracker;

    const auto removed = make_tracking_handler(HandlerType::ExternalMQTT, removed_tracker);
    handler->register_handler("external/topic", removed);
    handler->register_handler("external/topic", make_tracking_handler(HandlerType::ExternalMQTT, kept_tracker));
    handler->unregister_handler("external/topic", removed);

    handler->add(create_external_mqtt_message("external/topic", 1));
    kept_tracker.wait_for_count(1);

    CHECK(kept_tracker.count() == 1);
    CHECK(removed_tracker.count() == 0);
}
