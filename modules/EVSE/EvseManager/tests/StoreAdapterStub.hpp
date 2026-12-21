// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <condition_variable>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "ModuleAdapterStub.hpp"

namespace module::stub {

// In-memory kvs, and a power meter whose transaction commands are recorded and answered with OK
struct StoreAdapterStub : public QuietModuleAdapterStub {
    std::map<std::string, json> values;
    std::vector<std::string> stored_keys;
    std::vector<std::string> meter_started;
    std::vector<json> meter_start_requests;
    std::vector<std::string> meter_stopped;
    // the power meter returns this start OCMF with stop_transaction
    std::optional<std::string> meter_start_signed_meter_data;
    // the power meter returns this OCMF as the signed record with stop_transaction
    std::optional<std::string> meter_signed_meter_data;
    // the power meter answers start_transaction or stop_transaction with UNEXPECTED_ERROR
    bool meter_start_fails{false};
    bool meter_stop_fails{false};
    // this many store commands fail before the next one succeeds
    int failing_stores{0};

    Result call_fn(const Requirement&, const std::string& cmd, Parameters p) override {
        if (cmd == "store") {
            if (failing_stores > 0) {
                --failing_stores;
                throw std::runtime_error("store failed");
            }
            values[p.at("key")] = p.at("value");
            stored_keys.push_back(p.at("key"));
            return json(nullptr);
        }
        if (cmd == "load") {
            const auto it = values.find(p.at("key"));
            return it == values.end() ? json(nullptr) : it->second;
        }
        if (cmd == "delete") {
            values.erase(p.at("key").get<std::string>());
            return json(nullptr);
        }
        if (cmd == "exists") {
            return json(values.count(p.at("key")) > 0);
        }
        if (cmd == "start_transaction") {
            meter_started.push_back(p.at("value").at("transaction_id"));
            meter_start_requests.push_back(p.at("value"));
            if (meter_start_fails) {
                return json{{"status", "UNEXPECTED_ERROR"}, {"error", "start failed"}};
            }
            return json{{"status", "OK"}};
        }
        if (cmd == "stop_transaction") {
            meter_stopped.push_back(p.at("transaction_id"));
            if (meter_stop_fails) {
                return json{{"status", "UNEXPECTED_ERROR"}, {"error", "no such transaction"}};
            }
            json response{{"status", "OK"}};
            if (meter_start_signed_meter_data.has_value()) {
                response["start_signed_meter_value"] = {{"signed_meter_data", meter_start_signed_meter_data.value()},
                                                        {"signing_method", "ECDSA"},
                                                        {"encoding_method", "OCMF"}};
            }
            if (meter_signed_meter_data.has_value()) {
                response["signed_meter_value"] = {{"signed_meter_data", meter_signed_meter_data.value()},
                                                  {"signing_method", "ECDSA"},
                                                  {"encoding_method", "OCMF"}};
            }
            return response;
        }
        return {};
    }
};

// Store commands (with block_meter also power meter transaction commands) block until release(), as a slow
// module answering over MQTT would
struct BlockingStoreAdapterStub : public StoreAdapterStub {
    std::mutex mutex;
    std::condition_variable cv;
    bool released{false};
    bool entered{false};
    bool block_meter{false};

    void release() {
        {
            const std::lock_guard<std::mutex> lock(mutex);
            released = true;
        }
        cv.notify_all();
    }

    void wait_until_entered() {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [this]() { return entered; });
    }

    Result call_fn(const Requirement& req, const std::string& cmd, Parameters p) override {
        const bool meter_command = cmd == "start_transaction" or cmd == "stop_transaction";
        if (cmd == "store" or (block_meter and meter_command)) {
            std::unique_lock<std::mutex> lock(mutex);
            entered = true;
            cv.notify_all();
            cv.wait(lock, [this]() { return released; });
        }
        return StoreAdapterStub::call_fn(req, cmd, std::move(p));
    }
};

} // namespace module::stub
