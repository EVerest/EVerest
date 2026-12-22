// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <everest_api_module_helpers/ApiHelper.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using everest::lib::API::ApiHelper;
using namespace std::chrono_literals;

// long enough for a loaded CI machine, only waited for in full when a test fails
constexpr auto patience = 10s;

// Holds a request handler back until the test opens it. Shared with the handler, which may still run when the
// test body has returned after a failed assertion.
class Gate {
public:
    // called by the handler; gives up after a while, so that a failing test ends
    void pass() {
        entered.set_value();
        (void)opened_future.wait_for(patience);
    }
    bool wait_until_entered() {
        return entered_future.wait_for(patience) == std::future_status::ready;
    }
    void open() {
        opened.set_value();
    }

private:
    std::promise<void> entered;
    std::future<void> entered_future{entered.get_future()};
    std::promise<void> opened;
    std::shared_future<void> opened_future{opened.get_future()};
};

// Hands the test the handlers the helper subscribes and records everything it publishes.
class FakeMqttProvider : public everest::lib::API::Mqtt::MqttProviderInterface {
public:
    using MqttProviderInterface::publish;

    void publish(const std::string& topic, const std::string& data) override {
        record(topic, data);
    }

    void publish(const std::string& topic, bool data) override {
        record(topic, data ? "true" : "false");
    }

    Everest::UnsubscribeToken subscribe(const std::string& topic,
                                        std::function<void(std::string)> handler) const override {
        handlers[topic] = std::move(handler);
        return {};
    }

    // delivers a message of the client like the external MQTT thread of the module does
    void deliver(std::string const& api_topic, std::string const& data) {
        const auto suffix = "/" + api_topic;
        for (auto const& [topic, handler] : handlers) {
            if (topic.size() >= suffix.size() and
                topic.compare(topic.size() - suffix.size(), suffix.size(), suffix) == 0) {
                handler(data);
                return;
            }
        }
        FAIL() << "nothing subscribed for " << api_topic;
    }

    // the first message published to the topic, nothing if there is none in time
    std::optional<std::string> wait_for(std::string const& topic) {
        std::unique_lock<std::mutex> lock(mutex);
        std::optional<std::string> result;
        published_cv.wait_for(lock, patience, [&] {
            for (auto const& [published_topic, data] : published) {
                if (published_topic == topic) {
                    result = data;
                    return true;
                }
            }
            return false;
        });
        return result;
    }

    std::vector<std::string> published_topics() {
        std::lock_guard<std::mutex> lock(mutex);
        std::vector<std::string> result;
        for (auto const& [topic, data] : published) {
            result.push_back(topic);
        }
        return result;
    }

private:
    void record(std::string const& topic, std::string const& data) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            published.emplace_back(topic, data);
        }
        published_cv.notify_all();
    }

    mutable std::map<std::string, std::function<void(std::string)>> handlers;
    std::mutex mutex;
    std::condition_variable published_cv;
    std::vector<std::pair<std::string, std::string>> published;
};

std::string request(std::string const& reply_to, std::string const& payload = "") {
    auto result = R"({"headers":{"replyTo":")" + reply_to + R"("})";
    if (not payload.empty()) {
        result += R"(,"payload":)" + payload;
    }
    return result + "}";
}

using Topics = std::vector<std::string>;

class ApiRequest : public ::testing::Test {
protected:
    void SetUp() override {
        helper->subscribe_api_request("sync", [] { return true; });
    }

    // Returns once every request delivered before has been dealt with: the requests are executed in order.
    // Adds one message to the published ones.
    bool all_requests_handled() {
        const auto reply_to = "client/reply/sync" + std::to_string(sync_count++);
        mqtt.deliver("sync", request(reply_to));
        return mqtt.wait_for(reply_to).has_value();
    }

    ModuleInfo info{};
    FakeMqttProvider mqtt;
    std::unique_ptr<ApiHelper> helper{
        std::make_unique<ApiHelper>(info, mqtt, std::map<std::string, std::size_t>{{"test", 1}}, nullptr)};
    int sync_count{0};
};

TEST_F(ApiRequest, payload_is_passed_to_the_handler_and_the_result_published_as_reply) {
    helper->subscribe_api_request<int>("double", [](int value) { return std::to_string(2 * value); });

    mqtt.deliver("double", request("client/reply/1", "21"));

    EXPECT_EQ(mqtt.wait_for("client/reply/1"), "42");
}

TEST_F(ApiRequest, request_without_payload) {
    helper->subscribe_api_request("is_ready", [] { return true; });

    mqtt.deliver("is_ready", request("client/reply/1"));

    EXPECT_EQ(mqtt.wait_for("client/reply/1"), "true");
}

TEST_F(ApiRequest, request_without_reply_to_is_executed_and_not_answered) {
    auto executed = std::make_shared<std::atomic<int>>(0);
    helper->subscribe_api_request<int>("set", [executed](int value) {
        *executed += value;
        return true;
    });

    mqtt.deliver("set", R"({"payload":7})");

    ASSERT_TRUE(all_requests_handled());
    EXPECT_EQ(*executed, 7);
    EXPECT_EQ(mqtt.published_topics(), Topics{"client/reply/sync0"});
}

TEST_F(ApiRequest, request_that_is_refused_is_neither_executed_nor_answered) {
    auto executed = std::make_shared<std::atomic<int>>(0);
    helper->subscribe_api_request<int>("set", [executed](int) {
        (*executed)++;
        return true;
    });

    mqtt.deliver("set", request("client/reply/1", R"("not a number")"));
    mqtt.deliver("set", request("client/reply/2"));        // payload missing
    mqtt.deliver("set", request("everest/internal", "1")); // replyTo in the namespace of the framework
    mqtt.deliver("set", "not json");

    ASSERT_TRUE(all_requests_handled());
    EXPECT_EQ(*executed, 0);
    EXPECT_EQ(mqtt.published_topics(), Topics{"client/reply/sync0"});
}

TEST_F(ApiRequest, request_whose_handler_throws_is_not_answered_and_the_next_one_is) {
    helper->subscribe_api_request<int>("divide", [](int value) {
        if (value == 0) {
            throw std::runtime_error("the called module failed");
        }
        return std::to_string(100 / value);
    });

    mqtt.deliver("divide", request("client/reply/1", "0"));
    mqtt.deliver("divide", request("client/reply/2", "4"));

    EXPECT_EQ(mqtt.wait_for("client/reply/2"), "25");
    EXPECT_EQ(mqtt.published_topics(), Topics{"client/reply/2"});
}

TEST_F(ApiRequest, the_receiving_thread_does_not_wait_for_the_handler) {
    auto gate = std::make_shared<Gate>();
    helper->subscribe_api_request("slow", [gate] {
        gate->pass();
        return true;
    });

    // deliver() returning while the handler waits shows that the handler does not run on this thread
    mqtt.deliver("slow", request("client/reply/slow"));
    ASSERT_TRUE(gate->wait_until_entered());
    EXPECT_TRUE(mqtt.published_topics().empty());

    gate->open();
    EXPECT_EQ(mqtt.wait_for("client/reply/slow"), "true");
}

TEST_F(ApiRequest, requests_are_executed_in_the_order_they_arrive) {
    auto gate = std::make_shared<Gate>();
    helper->subscribe_api_request("first", [gate] {
        gate->pass();
        return true;
    });
    helper->subscribe_api_request<int>("second", [](int value) { return std::to_string(value); });

    mqtt.deliver("first", request("client/reply/1"));
    ASSERT_TRUE(gate->wait_until_entered());
    mqtt.deliver("second", request("client/reply/2", "2"));
    mqtt.deliver("second", request("client/reply/3", "3"));
    // not a proof by itself: a request that overtakes would usually have been answered by now
    std::this_thread::sleep_for(100ms);
    EXPECT_TRUE(mqtt.published_topics().empty()) << "a request overtook the one that is waiting";

    gate->open();
    ASSERT_TRUE(all_requests_handled());
    EXPECT_EQ(mqtt.published_topics(),
              (Topics{"client/reply/1", "client/reply/2", "client/reply/3", "client/reply/sync0"}));
}

TEST_F(ApiRequest, request_topic_handler_runs_off_the_receiving_thread) {
    auto handled_on = std::make_shared<std::promise<std::thread::id>>();
    auto handled_on_future = handled_on->get_future();
    helper->subscribe_api_request_topic("raw", [handled_on](std::string const& data) {
        handled_on->set_value(std::this_thread::get_id());
        return data == "1";
    });

    mqtt.deliver("raw", "1");

    ASSERT_EQ(handled_on_future.wait_for(patience), std::future_status::ready);
    EXPECT_NE(handled_on_future.get(), std::this_thread::get_id());
}

TEST_F(ApiRequest, stop_drops_the_queued_requests_and_lets_the_running_one_finish) {
    auto gate = std::make_shared<Gate>();
    auto executed = std::make_shared<std::atomic<int>>(0);
    helper->subscribe_api_request("slow", [gate] {
        gate->pass();
        return true;
    });
    helper->subscribe_api_request("count", [executed] {
        (*executed)++;
        return true;
    });
    mqtt.deliver("slow", request("client/reply/slow"));
    ASSERT_TRUE(gate->wait_until_entered());
    mqtt.deliver("count", request("client/reply/1"));
    mqtt.deliver("count", request("client/reply/2"));

    helper->stop_requests();
    mqtt.deliver("count", request("client/reply/3"));
    gate->open();
    helper.reset(); // waits for the worker

    EXPECT_EQ(*executed, 0);
    EXPECT_EQ(mqtt.published_topics(), Topics{"client/reply/slow"});
}

TEST_F(ApiRequest, destruction_drops_the_queued_requests) {
    auto gate = std::make_shared<Gate>();
    auto executed = std::make_shared<std::atomic<int>>(0);
    helper->subscribe_api_request("slow", [gate] {
        gate->pass();
        return true;
    });
    helper->subscribe_api_request("count", [executed] {
        (*executed)++;
        return true;
    });
    mqtt.deliver("slow", request("client/reply/slow"));
    ASSERT_TRUE(gate->wait_until_entered());
    mqtt.deliver("count", request("client/reply/1"));

    auto destroyed = std::async(std::launch::async, [this] { helper.reset(); });
    // the destructor has to wait for the running request; give it time to get there
    EXPECT_EQ(destroyed.wait_for(100ms), std::future_status::timeout);
    gate->open();
    ASSERT_EQ(destroyed.wait_for(patience), std::future_status::ready);

    EXPECT_EQ(*executed, 0);
}

} // namespace
