// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

// TestFixture for FsmContext-based tests: wires PublisherSink + TimerSink +
// MockPeerActions into a freshly constructed FsmContext per Catch2 SECTION.
// Mocks record peer calls; the fixture exposes them by reference so tests can
// assert the recorded interactions.

#include "../main/FsmContext.hpp"
#include "PeerMocks.hpp"
#include "PublisherSink.hpp"
#include "SelectionCar.hpp"
#include "TimerSink.hpp"
#include <everest_api_types/ev_controller/codec.hpp>

#include <everest_api_types/utilities/Topics.hpp>

#include <algorithm>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace module::test {

inline DcInletVoltage sample_inlet_voltage(float voltage) {
    return {voltage, date::format("%FT%TZ", date::utc_clock::now())};
}

// The value of `opt`. Throws, and so fails the running test, when `opt` is empty.
template <typename T> const T& value_of(const std::optional<T>& opt) {
    if (!opt.has_value()) {
        throw std::logic_error("expected a value, got an empty optional");
    }
    return *opt;
}

template <typename T> T value_of(std::optional<T>&& opt) {
    if (!opt.has_value()) {
        throw std::logic_error("expected a value, got an empty optional");
    }
    return std::move(*opt);
}

inline bool contains_substr(const std::vector<std::string>& records, const std::string& needle) {
    return std::any_of(records.begin(), records.end(),
                       [&](const std::string& r) { return r.find(needle) != std::string::npos; });
}

// First index whose record contains `needle`, or -1 if absent. Used to assert
// ordering between recorded peer calls.
inline int index_of_substr(const std::vector<std::string>& records, const std::string& needle) {
    for (size_t i = 0; i < records.size(); ++i) {
        if (records[i].find(needle) != std::string::npos) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

inline bool topic_recorded(const PublisherSink& sink, const std::string& topic) {
    return std::any_of(sink.records.begin(), sink.records.end(), [&](const auto& kv) { return kv.first == topic; });
}

inline std::string payload_for(const PublisherSink& sink, const std::string& topic) {
    auto it = std::find_if(sink.records.begin(), sink.records.end(), [&](const auto& kv) { return kv.first == topic; });
    return it == sink.records.end() ? std::string{} : it->second;
}

inline std::string last_payload_for(const PublisherSink& sink, const std::string& topic) {
    auto it =
        std::find_if(sink.records.rbegin(), sink.records.rend(), [&](const auto& kv) { return kv.first == topic; });
    return it == sink.records.rend() ? std::string{} : it->second;
}

// Aggregates the recorders FsmContext drives through PeerActions. Tests
// inspect `bsp.records`, `iso.records`, `slac.records`, `kvs.records` and
// the typed last-value fields under each mock.
struct ActionMocks {
    MockBoardSupport bsp;
    MockIso15118Ev iso;
    MockEvSlac slac;
    // What IsoPeer::admit answers for a session-tagged event.
    bool iso_admits{true};
    // Internal-side publish records (the ev_manager interface vars).
    int internal_bsp_event_count{0};
    int internal_ev_info_count{0};

    // Out-of-band error raise/clear records (mirrors p_main error
    // interaction, driven from the loop thread via the ErrorSink seam).
    std::vector<std::string> error_raises;
    std::vector<std::string> error_clears;
    // Errors the framework reports as currently active. is_active() consults
    // this set so a clear of an inactive error is a no-op (publishes a
    // Rejected ack instead of silently doing nothing).
    std::vector<std::pair<std::string, std::string>> active_errors;
};

// Build a PeerActions pack wired through the supplied ActionMocks recorder.
inline PeerActions make_peer_actions(ActionMocks& mocks) {
    PeerActions actions;

    actions.bsp.set_cp = [&mocks](::types::ev_board_support::EvCpState s) { mocks.bsp.call_set_cp_state(s); };
    actions.bsp.allow_power_on = [&mocks](bool v) { mocks.bsp.call_allow_power_on(v); };
    actions.bsp.set_ac_max_current = [&mocks](float a) { mocks.bsp.call_set_ac_max_current(static_cast<double>(a)); };
    actions.bsp.set_three_phases = [&mocks](bool v) { mocks.bsp.call_set_three_phases(v); };
    actions.bsp.enable = [&mocks](bool v) { mocks.bsp.call_enable(v); };
    actions.bsp.present = true;

    actions.iso.start_charging = [&mocks](const CarProfile& start, IsoStartBehaviors behaviors) {
        return mocks.iso.call_start_charging(start, behaviors);
    };
    actions.iso.set_connector_lock_fault = [&mocks](auto code, auto explanation) {
        mocks.iso.records.push_back(code + ":" + explanation);
    };
    actions.iso.permit_ac_start = [&mocks] { mocks.iso.records.push_back("permit_ac_start()"); };
    actions.iso.stop_charging = [&mocks]() { mocks.iso.call_stop_charging(); };
    actions.iso.emergency_shutdown = [&mocks] { mocks.iso.records.push_back("emergency_shutdown()"); };
    actions.iso.pause_charging = [&mocks]() { mocks.iso.call_pause_charging(); };
    actions.iso.update_dc_current_limits = [&mocks](float current, float, float discharge) {
        mocks.iso.last_discharge_current = discharge;
        mocks.iso.records.push_back("charge_current=" + std::to_string(current));
    };
    actions.iso.update_soc = [&mocks](float pct) { mocks.iso.call_update_soc(static_cast<double>(pct)); };
    actions.iso.set_dc_params = [&mocks](const ::types::iso15118::DcEvParameters& params) {
        mocks.iso.call_set_dc_params(params);
    };
    actions.iso.abort_charging = [&mocks]() { mocks.iso.call_abort_charging(); };
    actions.iso.cp_state_changed = [&mocks](::types::iso15118::CpState st) { mocks.iso.call_cp_state_changed(st); };
    actions.iso.update_present_values = [&mocks](const ::types::iso15118::EvPresentValues& values) {
        mocks.iso.call_update_present_values(values);
    };
    actions.iso.admit = [&mocks](std::uint32_t session, bool ended) {
        mocks.iso.records.push_back("admit(session=" + std::to_string(session) + ",ended=" + (ended ? "1" : "0") + ")");
        return mocks.iso_admits;
    };

    actions.slac.reset = [&mocks]() { mocks.slac.call_reset(); };
    actions.slac.trigger_matching = [&mocks]() -> bool { return mocks.slac.call_trigger_matching(); };
    actions.slac.present = true;

    actions.publisher.bsp_event = [&mocks](const ::types::board_support_common::BspEvent&) {
        mocks.internal_bsp_event_count++;
    };
    actions.publisher.ev_info = [&mocks](const ::types::evse_manager::EVInfo&) { mocks.internal_ev_info_count++; };
    actions.publisher.present = true;

    actions.error.raise = [&mocks](const std::string& type, const std::string& sub_type, const std::string& message,
                                   Everest::error::Severity) {
        mocks.error_raises.emplace_back("raise(type=" + type + ",sub=" + sub_type + ",msg=" + message + ")");
    };
    actions.error.clear = [&mocks](const std::string& type, const std::optional<std::string>& sub_type) {
        mocks.error_clears.emplace_back("clear(type=" + type + ",sub=" + sub_type.value_or("") + ")");
    };
    actions.error.is_active = [&mocks](const std::string& type, const std::string& sub_type) -> bool {
        for (const auto& [t, s] : mocks.active_errors) {
            if (t == type && s == sub_type) {
                return true;
            }
        }
        return false;
    };
    actions.error.present = true;

    return actions;
}

inline Event pilot_input(::types::board_support_common::Event pilot) {
    return Event{BspEventPayload{::types::board_support_common::BspEvent{pilot}}};
}

inline API_types::ev_controller::CarProfilePatch car_patch(const char* protocol, const char* service) {
    return {{{"protocols", {protocol}}, {"services", {service}}}};
}

inline StateId published_state(const std::string& payload) {
    using namespace API_types::ev_controller;
    const auto report = deserialize<StateReport>(payload);
    if (report.substate == Substate::ChargerFault)
        return StateId::ChargerFault;
    if (report.substate == Substate::Paused || report.substate == Substate::ChargerPaused)
        return StateId::Paused;
    if (report.substate == Substate::ChargingPwmPaused)
        return StateId::ChargingPwmPaused;
    if (report.substate == Substate::BcbToggling)
        return StateId::BcbToggling;
    switch (report.state) {
    case State::Disabled:
        return StateId::Disabled;
    case State::Unplugged:
        return StateId::Unplugged;
    case State::Plugged:
        return StateId::Plugged;
    case State::AcBasic:
        return StateId::AcBasic;
    case State::NoCommonMode:
        return StateId::NoCommonMode;
    case State::SlacMatching:
        return StateId::SlacMatching;
    case State::V2GNegotiating:
        return StateId::V2GNegotiating;
    case State::Charging:
        return StateId::Charging;
    case State::Done:
        return StateId::Done;
    case State::Stopping:
        return StateId::Stopping;
    case State::Faulted:
        return StateId::Faulted;
    default:
        throw std::logic_error("unknown state");
    }
}

struct TestFixture {
    Conf cfg{};
    nlohmann::json profile = nlohmann::json::parse(
        R"({"mode":"conformant","protocols":["IEC61851"],"services":["AC"],"payment":["EIM"],"inlet":"Combo","battery":{"capacity_wh":60000,"initial_soc_pct":30,"target_soc_pct":100,"soc_curve":[{"soc_pct":80,"current_fraction":1},{"soc_pct":100,"current_fraction":0.2}]},"ac":{"nominal_voltage":230,"voltage_min":207,"voltage_max":253,"max_current_a":16,"phases":3},"dc":{"max_current_a":300,"max_power_w":150000,"voltage_min":150,"voltage_max":900,"target_current_a":5,"target_voltage_v":200},"behaviors":{"slac_fallback_s":20,"ac_hlc_trigger":"nominal_or_fallback","on_pwm_off_during_iso":"hold_c","at_target":"idle","inlet_lock":"lock_on_plug"},"session":{"departure_time_s":86400,"e_amount_wh":0}})");
    ev_API::Topics topics;
    ActionMocks mocks;
    PublisherSink sink;
    TimerSink timer;

    TestFixture() {
        cfg.car = profile.dump();
        cfg.soc_source = "internal";
        cfg.publish_bsp_measurements = false;
        cfg.tick_interval_ms = 250;
        cfg.cfg_heartbeat_interval_ms = 0;
        cfg.enabled_at_startup = false;
        cfg.hlc_device = "lo";
        cfg.evcc_id = "02:00:00:00:00:01";
        cfg.response_timeout_ms = 0;

        topics.setup("test_module", "ev_controller", 1);
    }

    std::unique_ptr<FsmContext> make_ctx() {
        cfg.car = profile.dump();
        return std::make_unique<FsmContext>(
            make_peer_actions(mocks),
            [this](const std::string& topic, const std::string& payload) { sink(topic, payload); },
            [this](std::chrono::milliseconds ms) { timer.arm(ms); }, [this]() { timer.cancel(); },
            [this](int ms) { timer.arm_tick(ms); }, [this]() { timer.disarm_tick(); },
            [this](Event ev) { timer.record_enqueue(std::move(ev)); },
            [this](std::chrono::milliseconds ms) { timer.arm_curve(ms); }, cfg, topics);
    }
};

// `set_mode` starts or retargets a session of that mode, preserving any
// payment/bpt/mcs/curve already staged.
inline Session& ensure_session(FsmContext& ctx) {
    if (!ctx.vars.session) {
        ctx.vars.session.emplace();
    }
    return *ctx.vars.session;
}

inline void set_mode(FsmContext& ctx, API_types::ev_controller::ChargeMode mode) {
    configure_mode(ctx.pending_car, mode);
    if (ctx.active_car)
        configure_mode(*ctx.active_car, mode);
    ensure_session(ctx).selected = car_api::Selected{
        ctx.car().protocols.front(), ctx.car().services.front(),
        mode == car_api::ChargeMode::AcIec ? std::optional<car_api::CarPayment>{} : car_api::CarPayment::EIM};
}

inline void power_flowing(FsmContext& ctx) {
    ctx.vars.commanded_cp = ::types::ev_board_support::EvCpState::C;
    ctx.vars.transferring = true;
    ctx.vars.power_allowed = true;
    ctx.vars.dc_power_delivery = true;
    ctx.vars.board_power_on = true;
}

inline void clear_session(FsmContext& ctx) {
    ctx.vars.session.reset();
}

} // namespace module::test
