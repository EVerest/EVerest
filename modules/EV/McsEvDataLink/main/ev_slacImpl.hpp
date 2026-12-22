// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#ifndef MAIN_EV_SLAC_IMPL_HPP
#define MAIN_EV_SLAC_IMPL_HPP

//
// AUTO GENERATED - MARKED REGIONS WILL BE KEPT
// template version 4
//

#include <generated/interfaces/ev_slac/Implementation.hpp>

#include "../McsEvDataLink.hpp"

// ev@75ac1216-19eb-4182-a85c-820f1fc2c091:v1
// insert your custom include headers here
#include <atomic>
#include <functional>
#include <memory>
#include <string>

#include <everest/io/event/event_fd.hpp>
#include <everest/util/async/lifecycle_gate.hpp>
#include <everest/util/async/monitor.hpp>

#include "datalink_controller.hpp"
// ev@75ac1216-19eb-4182-a85c-820f1fc2c091:v1

namespace module {
namespace main {

struct Conf {
    std::string device;
    int link_detect_timeout_ms;
    bool neighbor_liveness;
    int liveness_grace_ms;
    bool publish_connector_mac;
};

class ev_slacImpl : public ev_slacImplBase {
public:
    ev_slacImpl() = delete;
    ev_slacImpl(Everest::ModuleAdapter* ev, const Everest::PtrContainer<McsEvDataLink>& mod, Conf& config) :
        ev_slacImplBase(ev, "main"), mod(mod), config(config){};

    // ev@8ea32d28-373f-4c90-ae5e-b4fcc74e2a61:v1
    // insert your public definitions here
    /// Calls the idempotent shutdown() in case the framework did not.
    ~ev_slacImpl() override;
    // ev@8ea32d28-373f-4c90-ae5e-b4fcc74e2a61:v1

protected:
    // command handler functions (virtual)
    virtual void handle_reset() override;
    virtual bool handle_trigger_matching() override;

    // ev@d2d1847a-7b88-41dd-ad07-92785f06f5c4:v1
    // insert your protected definitions here
    // ev@d2d1847a-7b88-41dd-ad07-92785f06f5c4:v1

private:
    [[maybe_unused]] const Everest::PtrContainer<McsEvDataLink>& mod;
    [[maybe_unused]] const Conf& config;

    virtual void init() override;
    virtual void ready() override;
    void shutdown() override;

    // ev@3370e4dd-95f4-47a9-aaec-ea76f34a66c9:v1
    datalink_controller::config controller_config() const;
    datalink_controller::callbacks controller_callbacks();
    /// Runs the io event loop on the caller's thread until shutdown() stops it.
    void run_event_loop();
    /// Run \p post on the controller with the lifecycle monitor held for the whole call.
    /// \return what \p post returned, or false (with a warning naming \p command) if the controller is unusable.
    bool post_command(char const* command, std::function<bool(datalink_controller&)> const& post);
    void raise_communication_fault(std::string const& message);
    void clear_communication_fault();

    /// Loop-exit flag for fd_event_handler::run.
    std::atomic<bool> online{true};
    /// Wakes the loop out of poll() so it can observe `online`.
    everest::lib::io::event::event_fd exit_event;

    /// Lifecycle gate plus fault state; the latter shares the monitor since raise/clear run on both thread kinds.
    struct LifecycleState : everest::lib::util::LifecycleStateT<datalink_controller> {
        bool communication_fault_raised{false};
        /// Its message; a changed reason replaces the error.
        std::string communication_fault_message;
    };
    everest::lib::util::monitor<LifecycleState> lifecycle_state;

    std::unique_ptr<datalink_controller> controller;
    // ev@3370e4dd-95f4-47a9-aaec-ea76f34a66c9:v1
};

// ev@3d7da0ad-02c2-493d-9920-0bbbd56b9876:v1
// insert other definitions here
// ev@3d7da0ad-02c2-493d-9920-0bbbd56b9876:v1

} // namespace main
} // namespace module

#endif // MAIN_EV_SLAC_IMPL_HPP
