// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace module::test {

// Captures FsmContext publish() calls in arrival order; wired as the
// `Publisher` callback in test fixtures.
class PublisherSink {
public:
    void operator()(const std::string& topic, const std::string& payload) {
        if (fail_once_on && topic == *fail_once_on) {
            fail_once_on.reset();
            throw std::runtime_error("simulated publish failure");
        }
        records.emplace_back(topic, payload);
    }

    std::vector<std::pair<std::string, std::string>> records;
    // The next publish on this topic throws.
    std::optional<std::string> fail_once_on;

    void clear() {
        records.clear();
    }
};

} // namespace module::test
