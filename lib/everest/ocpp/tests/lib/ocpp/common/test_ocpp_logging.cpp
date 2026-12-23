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
#include <vector>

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

class MessageLoggingSessionTest : public ::testing::Test {
protected:
    void SetUp() override {
        this->log_dir = libocpp_test::unique_temp_directory("ocpp_logging_session_test");
        this->logging = std::make_unique<MessageLogging>(true, this->log_dir.string(), "test", false, false, true, true,
                                                         true, false, true, nullptr);
        for (const auto& session : sessions) {
            std::filesystem::create_directories(this->log_dir / session);
            this->logging->start_session_logging(session, (this->log_dir / session).string());
        }
    }

    void TearDown() override {
        this->logging.reset();
        std::error_code ec;
        std::filesystem::remove_all(this->log_dir, ec);
    }

    int count_in_log(const std::filesystem::path& log_file, const std::string& text) const {
        std::ifstream is(this->log_dir / log_file);
        EXPECT_TRUE(is.is_open()) << log_file;
        std::stringstream buffer;
        buffer << is.rdbuf();
        const auto content = buffer.str();
        int count = 0;
        for (auto pos = content.find(text); pos != std::string::npos; pos = content.find(text, pos + text.size())) {
            count++;
        }
        return count;
    }

    const std::vector<std::string> sessions{"session_1", "session_2"};
    std::filesystem::path log_dir;
    std::unique_ptr<MessageLogging> logging;
};

TEST_F(MessageLoggingSessionTest, system_message_is_logged_once_per_log) {
    this->logging->sys("Disconnected");

    EXPECT_EQ(this->count_in_log("test.log", "Disconnected"), 1);
    EXPECT_EQ(this->count_in_log("test.html", "Disconnected"), 1);
    for (const auto& session : sessions) {
        EXPECT_EQ(this->count_in_log(std::filesystem::path(session) / "incomplete-ocpp.html", "Disconnected"), 1);
    }
}

TEST_F(MessageLoggingSessionTest, raw_message_is_logged_once_per_raw_log) {
    this->logging->raw("raw message", LogType::ChargePoint);

    EXPECT_EQ(this->count_in_log("test_raw.log", "raw message"), 1);
    EXPECT_EQ(this->count_in_log("test_raw.html", "raw message"), 1);
    EXPECT_EQ(this->count_in_log("test.html", "raw message"), 0);
    for (const auto& session : sessions) {
        const std::filesystem::path session_dir(session);
        EXPECT_EQ(this->count_in_log(session_dir / "incomplete-ocpp_raw.html", "raw message"), 1);
        EXPECT_EQ(this->count_in_log(session_dir / "incomplete-ocpp.html", "raw message"), 0);
    }
}

// The action of a request comes from the CSMS unchecked, so it must not end up as markup in the HTML log
TEST_F(MessageLoggingSessionTest, message_type_is_escaped_in_html_logs) {
    const std::string markup = "<script>alert(1)</script>";
    const std::string escaped = "&lt;script&gt;alert(1)&lt;/script&gt;";
    const std::string message = R"([2,"1",")" + markup + R"(",{}])";

    this->logging->central_system("Unknown", message);
    this->logging->raw(message, LogType::CentralSystem);

    // The action is logged as message type and again as part of the message
    EXPECT_EQ(this->count_in_log("test.html", escaped), 2);
    EXPECT_EQ(this->count_in_log("test.html", markup), 0);
    EXPECT_EQ(this->count_in_log("test_raw.html", escaped), 1);
    EXPECT_EQ(this->count_in_log("test_raw.html", markup), 0);
    for (const auto& session : sessions) {
        const std::filesystem::path session_dir(session);
        EXPECT_EQ(this->count_in_log(session_dir / "incomplete-ocpp.html", markup), 0);
        EXPECT_EQ(this->count_in_log(session_dir / "incomplete-ocpp_raw.html", markup), 0);
    }
}

} // namespace ocpp
