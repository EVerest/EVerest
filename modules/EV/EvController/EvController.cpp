// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "EvController.hpp"
#include "main/EvCtlRuntime.hpp"
#include "main/Events.hpp"
#include "main/FsmContext.hpp"
#include "main/IsoSession.hpp"

#include <everest/exceptions.hpp>
#include <everest/logging.hpp>
#include <everest_api_types/ev_controller/codec.hpp>
#include <everest_api_types/generic/codec.hpp>

#include <exception>

namespace module {

namespace API_generic = everest::lib::API::V1_0::types::generic;

void EvController::RuntimeDeleter::operator()(EvCtlRuntime* runtime) const {
    delete runtime;
}

void EvController::init() {
    invoke_init(*p_ev_manager);

    topics.setup(info.id, "ev_controller", 1);

    runtime.reset(new EvCtlRuntime(*this));
    runtime->register_m2e_subscriptions();
    runtime->register_peer_subscriptions();
}

void EvController::ready() {
    invoke_ready(*p_ev_manager);
    if (config.enabled_at_startup)
        runtime->enqueue(Event{EnableCmd{}});

    // NOLINTNEXTLINE(bugprone-unchecked-optional-access): engaged from construction until ~EvController resets it
    comm_check->start(config.cfg_communication_check_to_s);
    setup_heartbeat_generator();

    // An exception escaping the loop thread terminates the module. A stopped heartbeat signals loop failure.
    loop_thread = std::thread([this] {
        try {
            runtime->run(loop_online);
        } catch (const std::exception& e) {
            on_loop_abort(e.what());
        } catch (...) {
            on_loop_abort("unknown exception");
        }
    });
}

void EvController::on_loop_abort(const std::string& reason) {
    EVLOG_error << "EvController: loop thread aborting: " << reason;
    loop_online = false;
}

void EvController::shutdown() {
    invoke_shutdown(*p_ev_manager);
}

EvController::~EvController() {
    loop_online = false;
    if (runtime) {
        runtime->enqueue(Event{ShutdownEvt{}});
    }
    if (loop_thread.joinable()) {
        loop_thread.join();
    }
    // Detach MQTT handlers before destroying the objects they capture.
    runtime.reset();
    // Join the heartbeat thread while hb_id and mqtt are still alive.
    comm_check.reset();
}

void EvController::setup_heartbeat_generator() {
    auto topic = topics.everest_to_extern("heartbeat");
    // A false return stops the heartbeat thread. MQTT transport failures are asynchronous.
    auto action = [this, topic]() {
        if (!loop_online) {
            return false;
        }
        try {
            mqtt.publish(topic, API_generic::serialize(hb_id++));
        } catch (const std::exception& e) {
            EVLOG_error << "EvController: heartbeat publish failed: " << e.what();
            return false;
        } catch (...) {
            EVLOG_error << "EvController: heartbeat publish failed: unknown exception";
            return false;
        }
        return true;
    };
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access): engaged from construction until ~EvController resets it
    comm_check->heartbeat(config.cfg_heartbeat_interval_ms, action);
}

} // namespace module
