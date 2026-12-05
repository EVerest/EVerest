// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <atomic>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <chrono>
#include <exception>
#include <functional>
#include <future>
#include <optional>
#include <utility>
#include <variant>

#include <everest_api_types/utilities/Topics.hpp>

#include "MqttProviderInterface.hpp"

namespace everest::lib::API {

namespace internal {
template <class T> T to_internal_api(T x) {
    return x;
}
static const auto empty_payload = json();
} // namespace internal

using namespace std::chrono_literals;

enum class RequestReplyFailure {
    Timeout,
    InvalidReply,
};

template <class ValueT> class AsyncApiRequestReply {
public:
    AsyncApiRequestReply(Mqtt::MqttProviderInterface& mqtt_, Topics const& topic_generator_,
                         std::chrono::milliseconds timeout_ = 5s) :
        mqtt(mqtt_), topic_generator(topic_generator_), timeout(timeout_) {
    }
    std::optional<ValueT> create(std::string const& topic_id, json payload = json()) {
        auto result = create_or_failure(topic_id, std::move(payload));
        if (auto* value = std::get_if<ValueT>(&result)) {
            return std::move(*value);
        }
        return std::nullopt;
    }
    std::variant<ValueT, RequestReplyFailure> create_or_failure(std::string const& topic_id, json payload = json()) {
        using namespace std::literals::chrono_literals;
        using weak_promise = std::weak_ptr<std::promise<ValueT>>;
        // thread_local: constructing the generator seeds it from the entropy
        // source, which is too expensive to repeat for every request
        static thread_local boost::uuids::random_generator uuid_create;
        auto reply_topic = topic_generator.reply_to_everest(boost::uuids::to_string(uuid_create()));
        auto value_prom = std::make_shared<std::promise<ValueT>>();
        auto value_fut = value_prom->get_future();
        auto unsubscribe =
            mqtt.subscribe(reply_topic, [value_prom = weak_promise(value_prom)](const auto& raw_data) mutable {
                auto shared = value_prom.lock();
                if (not shared) {
                    EVLOG_info << "Request expired before arrival of response!\n\n" << raw_data;
                    return;
                }
                try {
                    shared->set_value(json::parse(raw_data));
                } catch (std::future_error const&) {
                    EVLOG_info << "Ignoring a further reply to an answered request\n\n" << raw_data;
                } catch (...) {
                    // The reply topic is unique to this request, so a reply that does not parse is final.
                    EVLOG_info << "Could not parse reply, answering the request with its default\n\n" << raw_data;
                    try {
                        shared->set_exception(std::current_exception());
                    } catch (std::future_error const&) {
                    }
                }
            });
        json req;
        req["headers"]["replyTo"] = reply_topic;
        if (not payload.empty()) {
            req["payload"] = std::move(payload);
        }
        mqtt.publish(topic_generator.everest_to_extern(topic_id), req.dump());

        std::variant<ValueT, RequestReplyFailure> result = RequestReplyFailure::Timeout;
        if (value_fut.wait_for(timeout) == std::future_status::ready) {
            try {
                result = value_fut.get();
            } catch (...) {
                result = RequestReplyFailure::InvalidReply;
            }
        }
        unsubscribe();
        return result;
    }

private:
    Mqtt::MqttProviderInterface& mqtt;
    Topics const& topic_generator;
    std::chrono::milliseconds timeout;
};

template <class ReplyT, class ReqT>
auto request_reply_handler(Mqtt::MqttProviderInterface& mqtt, Topics const& topic_generator, ReqT const& request,
                           std::string const& topic, int timeout_s) {
    using namespace internal;
    using ResultT = std::optional<decltype(to_internal_api(std::declval<ReplyT>()))>;
    ResultT result = std::nullopt;
    auto timeout = timeout_s < 1 ? std::chrono::seconds(999999) : std::chrono::seconds(timeout_s);
    AsyncApiRequestReply<ReplyT> requestReply(mqtt, topic_generator, timeout);
    auto reply = requestReply.create(topic, request);
    if (reply) {
        result.emplace(to_internal_api(reply.value()));
    } else {
        EVLOG_info << "topic: '" << topic + "' -> Reply to requested topic" << std::endl;
    }
    return result;
}

/// Sends \p request and waits at most \p timeout for the reply. Unlike request_reply_handler it tells a missing
/// reply from one that could not be used.
template <class ReplyT, class ReqT>
auto request_reply_handler_ms(Mqtt::MqttProviderInterface& mqtt, Topics const& topic_generator, ReqT const& request,
                              std::string const& topic, std::chrono::milliseconds timeout) {
    using namespace internal;
    using ResultT = std::variant<decltype(to_internal_api(std::declval<ReplyT>())), RequestReplyFailure>;
    AsyncApiRequestReply<ReplyT> requestReply(mqtt, topic_generator, timeout);
    auto reply = requestReply.create_or_failure(topic, request);
    if (auto* value = std::get_if<ReplyT>(&reply)) {
        try {
            return ResultT{to_internal_api(*value)};
        } catch (...) {
            return ResultT{RequestReplyFailure::InvalidReply};
        }
    }
    return ResultT{std::get<RequestReplyFailure>(reply)};
}

template <class ReplyT>
auto request_reply_handler(Mqtt::MqttProviderInterface& mqtt, Topics const& topic_generator, std::string const& topic,
                           int timeout_s) {
    return request_reply_handler<ReplyT>(mqtt, topic_generator, internal::empty_payload, topic, timeout_s);
}

} // namespace everest::lib::API
