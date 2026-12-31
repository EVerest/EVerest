// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <sstream>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include <ocpp/common/ocpp_logging.hpp>

#include <test_temp_paths.hpp>

namespace ocpp {

class MessageLoggingRotationTest : public ::testing::Test {
protected:
    void SetUp() override {
        this->log_dir = libocpp_test::unique_temp_directory("ocpp_logging_rotation_test");
    }

    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove_all(this->log_dir, ec);
    }

    std::string read_security_log() const {
        std::ifstream is(this->log_dir / "test.security.log");
        std::stringstream buffer;
        buffer << is.rdbuf();
        return buffer.str();
    }

    std::filesystem::path log_dir;
};

// The charge points react to RotatedWithDeletion by raising a SecurityLogWasCleared security event, which ends up
// in MessageLogging::security() again on the same logger. This must not deadlock.
TEST_F(MessageLoggingRotationTest, status_callback_can_log_security_event) {
    // shared with the worker thread, which outlives this test if it deadlocks
    struct State {
        std::shared_ptr<MessageLogging> logging;
        bool cleared_event_logged = false;
        std::promise<void> done;
    };
    auto state = std::make_shared<State>();
    std::weak_ptr<State> weak_state = state;

    // 1 byte maximum size and 1 file: every security event written to a non-empty log rotates it and deletes the
    // old file
    state->logging = std::make_shared<MessageLogging>(
        true, this->log_dir.string(), "test", false, false, false, false, false, true, false, nullptr,
        LogRotationConfig(false, 1, 1), [weak_state](LogRotationStatus status) {
            auto state = weak_state.lock();
            if (state == nullptr) {
                return;
            }
            if (status == LogRotationStatus::RotatedWithDeletion and not state->cleared_event_logged) {
                state->cleared_event_logged = true;
                state->logging->security("SecurityLogWasCleared");
            }
        });

    state->logging->security("first");

    auto finished = state->done.get_future();
    std::thread worker([state]() {
        state->logging->security("second");
        state->done.set_value();
    });

    if (finished.wait_for(std::chrono::seconds(10)) != std::future_status::ready) {
        // the worker is stuck on the logger mutex and can't be joined
        worker.detach();
        FAIL() << "MessageLogging::security() deadlocked when the status callback logged a security event";
    }
    worker.join();

    EXPECT_TRUE(state->cleared_event_logged);
    // the old file with "first" was deleted, the new one has the SecurityLogWasCleared event followed by the event
    // that caused the rotation
    EXPECT_EQ(this->read_security_log(), "SecurityLogWasCleared\nsecond\n");
}

} // namespace ocpp
