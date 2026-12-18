// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "EvCtlRuntime.hpp"

#include "CommandRouter.hpp"
#include "EventDispatch.hpp"
#include "IsoSession.hpp"
#include "PeerSubscriptions.hpp"
#include "RampInterpolator.hpp"
#include "SocIntegrator.hpp"
#include "states/Disabled.hpp"

#include <everest/exceptions.hpp>
#include <everest/iso15118_ev_session/session_setup.hpp>
#include <everest/logging.hpp>
#include <fmt/format.h>
#include <iso15118/ev/d2/timeouts.hpp>
#include <iso15118/ev/d20/timeouts.hpp>

#include <algorithm>
#include <cerrno>
#include <exception>
#include <filesystem>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace module {

namespace {
// Consume a pending fire before the next state installs its timer.
void disarm_and_flush(everest::lib::io::event::timer_fd& fd) {
    fd.set_timeout_ms(0);
    // EAGAIN means the nonblocking timerfd was already empty.
    errno = 0;
    if (fd.read() < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
        EVLOG_error << "EvController: timer_fd flush read failed: errno=" << errno;
    }
}

} // namespace

IsoSession::Settings iso_settings(const Conf& config, const std::filesystem::path& etc) {
    IsoSession::Settings settings;
    settings.device = config.hlc_device;
    settings.sae_inverter_profile_path = config.sae_inverter_profile_path;
    auto& vehicle = settings.vehicle;
    vehicle.evcc_id = config.evcc_id;
    vehicle.response_timeout_ms = config.response_timeout_ms;
    vehicle.authorization_timeout_ms = config.authorization_timeout_ms;
    vehicle.tls = config.tls;
    vehicle.allow_pnc_without_tls = config.allow_pnc_without_tls;
    vehicle.tls_version = config.tls_version;
    vehicle.verify_server_certificate = config.verify_server_certificate;
    vehicle.enable_tls_key_logging = config.enable_tls_key_logging;
    vehicle.tls_key_logging_path = config.tls_key_logging_path;
    vehicle.pki_path = config.pki_path;
    vehicle.v2g_root_cert_path = config.v2g_root_cert_path;
    vehicle.device_cert_chain_path = config.device_cert_chain_path;
    vehicle.device_key_path = config.device_key_path;
    vehicle.device_key_password_path = config.device_key_password_path;
    vehicle.pnc_contract_cert_chain_path = config.pnc_contract_cert_chain_path;
    vehicle.pnc_contract_key_path = config.pnc_contract_key_path;
    vehicle.pnc_contract_key_password_path = config.pnc_contract_key_password_path;
    vehicle.pnc_oem_prov_cert_path = config.pnc_oem_prov_cert_path;
    vehicle.pnc_oem_prov_key_path = config.pnc_oem_prov_key_path;
    vehicle.pnc_oem_prov_key_password_path = config.pnc_oem_prov_key_password_path;
    vehicle.pnc_contract_store_dir = config.pnc_contract_store_dir;
    vehicle.etc = etc;
    return settings;
}

EvCtlRuntime::EvCtlRuntime(EvController& mod_) : mod(mod_) {
    iso_session = std::make_unique<IsoSession>(iso_settings(mod.config, mod.info.paths.etc),
                                               [this](Event ev) { enqueue(std::move(ev)); });
    auto actions = build_peer_actions();

    // MqttProvider::publish() is void / fire-and-forget; there is no
    // delivery result to inspect. Contain any exception so a publish throw
    // from inside on_wake's flush loop cannot escape and kill the loop
    // thread; the failed topic is logged rather than silently dropped.
    auto publisher = [this](const std::string& topic, const std::string& payload) {
        try {
            mod.mqtt.publish(topic, payload);
        } catch (const std::exception& e) {
            EVLOG_error << "EvController: publish to '" << topic << "' failed: " << e.what();
        } catch (...) {
            EVLOG_error << "EvController: publish to '" << topic << "' failed: unknown exception";
        }
    };
    auto timer_arm = [this](std::chrono::milliseconds ms) {
        state_timer_fd.set_timeout_ms(static_cast<long long>(ms.count()));
    };
    auto timer_cancel = [this]() { disarm_and_flush(state_timer_fd); };
    auto tick_arm_fn = [this](int ms) { arm_tick(ms); };
    auto tick_disarm_fn = [this]() { disarm_tick(); };
    auto curve_enqueue = [this](Event ev) { enqueue(std::move(ev)); };
    auto curve_timer_arm = [this](std::chrono::milliseconds ms) { arm_curve_timer(ms); };

    ctx = std::make_unique<FsmContext>(
        std::move(actions), std::move(publisher), std::move(timer_arm), std::move(timer_cancel), std::move(tick_arm_fn),
        std::move(tick_disarm_fn), std::move(curve_enqueue), std::move(curve_timer_arm), mod.config, mod.get_topics());
    if (!mod.r_inlet_lock.empty()) {
        inlet_timer_fd.set_single_shot(true);
        const auto timeout = std::chrono::milliseconds(mod.config.inlet_lock_confirmation_timeout_ms);
        ctx->inlet_lock = InletLock(timeout, [this, timeout](InletLock::Command command) {
            if (command == InletLock::Command::Lock) {
                if (ctx->inlet_lock.deadline() && !inlet_timer_fd.set_timeout_ms(timeout.count())) {
                    throw std::runtime_error("Could not arm inlet lock timeout");
                }
                mod.r_inlet_lock.front()->call_lock();
            } else {
                inlet_timer_fd.set_timeout_ms(0);
                mod.r_inlet_lock.front()->call_unlock();
            }
        });
    }
}

EvCtlRuntime::~EvCtlRuntime() {
    // Peer subscriptions have no detach token. Stop accepting deliveries before tearing down the queue.
    accepting_events.store(false);

    // Detach command handlers while their captured runtime is still alive.
    for (auto& token : command_router_tokens) {
        if (token) {
            try {
                token();
            } catch (const std::exception& ex) {
                EVLOG_warning << "EvController: exception while detaching m2e subscription: " << ex.what();
            } catch (...) {
                EVLOG_warning << "EvController: unknown exception while detaching m2e subscription";
            }
        }
    }
    command_router_tokens.clear();
}

PeerActions EvCtlRuntime::build_peer_actions() {
    PeerActions a;

    // BSP: always present (ev_board_support requirement is required, min_connections=1).
    // `present` is set in the same block that wires the functions so presence
    // implies every BSP function is set.
    auto* bsp = mod.r_ev_board_support.get();
    a.bsp.set_cp = [bsp](::types::ev_board_support::EvCpState s) { bsp->call_set_cp_state(s); };
    a.bsp.allow_power_on = [bsp](bool on) { bsp->call_allow_power_on(on); };
    a.bsp.set_ac_max_current = [bsp](float c) { bsp->call_set_ac_max_current(static_cast<double>(c)); };
    a.bsp.set_three_phases = [bsp](bool p) { bsp->call_set_three_phases(p); };
    a.bsp.enable = [bsp](bool on) { bsp->call_enable(on); };
    a.bsp.present = true;

    auto* iso = iso_session.get();
    a.iso.start_charging = [iso](const CarProfile& car, IsoStartBehaviors behaviors) {
        return iso->start_charging(car, behaviors);
    };
    a.iso.set_connector_lock_fault = [iso](auto code, auto explanation) {
        iso->set_connector_lock_fault(std::move(code), std::move(explanation));
    };
    a.iso.permit_ac_start = [this, iso] {
        const auto write_timeout = ctx->vars.iso20() ? iso15118::ev::d20::timeouts::MESSAGE
                                                     : iso15118::ev::d2::timeouts::MESSAGE_POWER_DELIVERY;
        ac_start.permit(
            write_timeout, [iso] { iso->permit_ac_start(); },
            [this] { ctx->set_cp(::types::ev_board_support::EvCpState::C); });
    };
    a.iso.stop_charging = [iso]() { iso->stop_charging(); };
    a.iso.emergency_shutdown = [iso] { iso->emergency_shutdown(); };
    a.iso.pause_charging = [iso]() { iso->pause_charging(); };
    a.iso.update_dc_current_limits = [iso](float target, float charge_limit, float discharge_limit) {
        iso->update_dc_current_limits(target, charge_limit, discharge_limit);
    };
    a.iso.update_soc = [iso](float pct) { iso->update_soc(pct); };
    a.iso.set_dc_params = [iso](const ::types::iso15118::DcEvParameters& params) { iso->set_dc_params(params); };
    a.iso.abort_charging = [iso]() { iso->abort_charging(); };
    a.iso.cp_state_changed = [iso](::types::iso15118::CpState s) { iso->cp_state_changed(s); };
    a.iso.update_present_values = [iso](const ::types::iso15118::EvPresentValues& values) {
        iso->update_present_values(values);
    };
    a.iso.admit = [iso](std::uint32_t session, bool ended) { return iso->admit(session, ended); };

    if (!mod.r_slac.empty()) {
        auto* slac = mod.r_slac[0].get();
        a.slac.reset = [slac]() { slac->call_reset(); };
        a.slac.trigger_matching = [slac]() { return slac->call_trigger_matching(); };
        a.slac.present = true;
    }

    auto* p = mod.p_main.get();
    a.publisher.bsp_event = [p](const ::types::board_support_common::BspEvent& e) { p->publish_bsp_event(e); };
    a.publisher.ev_info = [p](const ::types::evse_manager::EVInfo& info) { p->publish_ev_info(info); };
    a.publisher.present = true;

    // Raise and clear errors on the loop thread alongside FSM fault publications.
    a.error.raise = [p](const std::string& type, const std::string& sub_type, const std::string& message,
                        Everest::error::Severity severity) {
        auto err = p->error_factory->create_error(type, sub_type, message, severity);
        p->raise_error(err);
    };
    a.error.clear = [p](const std::string& type, const std::optional<std::string>& sub_type) {
        if (sub_type) {
            p->clear_error(type, *sub_type);
        } else {
            p->clear_error(type);
        }
    };
    a.error.is_active = [p](const std::string& type, const std::string& sub_type) -> bool {
        const auto monitor = p->error_state_monitor;
        return monitor && monitor->is_error_active(type, sub_type);
    };
    a.error.present = true;

    return a;
}

void EvCtlRuntime::run(std::atomic_bool& online) {
    // A failed epoll registration would leave the loop running without that event source.
    auto register_or_throw = [this](auto* fd, const auto& handler, const char* name) {
        if (!loop.register_event_handler(fd, handler)) {
            EVLOG_error << "EvController: failed to register " << name << " with event loop";
            throw std::runtime_error(std::string{"EvController: failed to register "} + name + " with event loop");
        }
    };

    register_or_throw(
        &wake_fd, [this]() { on_wake(); }, "wake_fd");
    register_or_throw(
        &state_timer_fd, [this]() { on_state_timer(); }, "state_timer_fd");
    register_or_throw(
        &tick_fd, [this]() { on_tick(); }, "tick_fd");
    register_or_throw(
        &curve_timer_fd, [this]() { on_curve_timer(); }, "curve_timer_fd");

    register_or_throw(
        &inlet_timer_fd, [this] { enqueue(Event{InletLockUpdate{}}); }, "inlet_timer_fd");
    ctx->publish_inlet_lock();
    fsm = std::make_unique<fsm::v2::FSM<StateBase>>(std::make_unique<Disabled>(*ctx));

    ctx->publish_behaviors();
    loop.run(online);
}

void EvCtlRuntime::wake() {
    // notify() bumps the wake_fd eventfd counter; on failure the loop is
    // never told to flush and the just-enqueued event is stranded until the
    // next unrelated wake. Surface it instead of losing the command silently.
    if (!wake_fd.notify()) {
        EVLOG_error << "EvController: wake_fd notify failed; a queued event may not be flushed promptly";
    }
}

void EvCtlRuntime::enqueue(Event ev) {
    if (not accepting_events.load()) {
        return;
    }
    ac_start.push(std::move(ev), [this](Event event) { queue.push(std::move(event)); });
    wake();
}

void EvCtlRuntime::on_wake() {
    // fd_event_handler already read() the wake_fd for us before invoking this handler.
    drain_step(fsm, *ctx, queue, mod.config.publish_bsp_measurements);
}

void EvCtlRuntime::drain_step(std::unique_ptr<fsm::v2::FSM<StateBase>>& fsm, FsmContext& ctx,
                              everest::lib::util::thread_safe_queue<Event>& queue, bool publish_bsp_measurements) {
    // Only the events queued now. One published meanwhile has woken wake_fd
    // again, so the loop serves the tick and the timers before it.
    std::vector<Event> batch;
    while (auto e = queue.try_pop()) {
        batch.push_back(std::move(*e));
    }
    // The EVSE sends its AC limit about ten times a second, and each limit the
    // states apply is a blocking board call. Every limit is recorded below in
    // order, but only the newest one of the batch reaches the states.
    const auto is_ac_limit = [](const Event& ev) {
        return std::holds_alternative<IsoAcMaxCurrentEvt>(ev.payload) ||
               std::holds_alternative<IsoAcTargetPowerEvt>(ev.payload);
    };
    const auto newest_limit = std::find_if(batch.rbegin(), batch.rend(), is_ac_limit);
    const Event* newest_limit_ev = newest_limit == batch.rend() ? nullptr : &*newest_limit;
    // One failed handler must leave the rest of the batch runnable.
    for (const auto& ev : batch) {
        // Publish framework errors on the loop thread so they are ordered with FSM faults.
        if (auto* rc = std::get_if<RaiseErrorCmd>(&ev.payload)) {
            try {
                ctx.raise_error(*rc);
            } catch (const std::exception& ex) {
                EVLOG_error << "EvController: exception in raise_error: " << ex.what();
            } catch (...) {
                EVLOG_error << "EvController: unknown exception in raise_error";
            }
            continue;
        }
        if (auto* cc = std::get_if<ClearErrorCmd>(&ev.payload)) {
            try {
                ctx.clear_error(*cc);
            } catch (const std::exception& ex) {
                EVLOG_error << "EvController: exception in clear_error: " << ex.what();
            } catch (...) {
                EVLOG_error << "EvController: unknown exception in clear_error";
            }
            continue;
        }
        if (auto patch = std::get_if<API_types::ev_controller::CarProfilePatch>(&ev.payload)) {
            ctx.patch_car(*patch);
            continue;
        }
        if (auto patch = std::get_if<API_types::ev_controller::BehaviorsPatch>(&ev.payload)) {
            ctx.set_behaviors(*patch);
            continue;
        }
        if (std::holds_alternative<API_types::ev_controller::ResetCar>(ev.payload)) {
            ctx.reset_car();
            continue;
        }
        if (std::holds_alternative<API_types::ev_controller::ForceUnlock>(ev.payload)) {
            if (fsm)
                handle_with_fault_isolation(fsm, ctx, ev, [&] { ctx.force_unlock(fsm->get_current_state_id()); });
            continue;
        }
        if (std::holds_alternative<QueryStateCmd>(ev.payload))
            ctx.publish_behaviors();
        const bool finished = std::holds_alternative<IsoV2GFinishedEvt>(ev.payload);
        const auto admit = [&ctx, &ev](bool ended) {
            try {
                return ctx.peer_actions.iso.admit(ev.iso_session, ended);
            } catch (const std::exception& ex) {
                EVLOG_error << "EvController: exception admitting an ISO 15118 session event: " << ex.what();
            } catch (...) {
                EVLOG_error << "EvController: unknown exception admitting an ISO 15118 session event";
            }
            return false;
        };
        // An event of a session that ended or was replaced is not this session's.
        if (ev.iso_session != 0) {
            if (!admit(false)) {
                const auto* update = std::get_if<IsoNegotiationEvt>(&ev.payload);
                const auto* milestone = update ? std::get_if<IsoMilestone>(&update->value) : nullptr;
                const bool acknowledged = milestone && *milestone == IsoMilestone::SessionStopAcknowledged;
                if ((acknowledged || finished) &&
                    ctx.vars.dc_sessions_on_plug.end(ev.iso_session, acknowledged
                                                                         ? InletLock::DcSession::StopAcknowledged
                                                                         : InletLock::DcSession::CommunicationLost) &&
                    fsm) {
                    const auto state = fsm->get_current_state_id();
                    if (state == StateId::Done || state == StateId::NoCommonMode || state == StateId::Disabled) {
                        feed_with_fault_isolation(fsm, ctx, Event{InletLockUpdate{}});
                    }
                }
                continue;
            }
        }
        try {
            apply_passthrough_vars(ctx, ev);
        } catch (const std::exception& ex) {
            EVLOG_error << "EvController: exception in apply_passthrough_vars kind=" << static_cast<int>(kind_of(ev))
                        << ": " << ex.what();
        } catch (...) {
            EVLOG_error << "EvController: unknown exception in apply_passthrough_vars kind="
                        << static_cast<int>(kind_of(ev));
        }
        if (fsm && (&ev == newest_limit_ev || !is_ac_limit(ev))) {
            feed_with_fault_isolation(fsm, ctx, ev);
        }
        // Released once the FSM has handled the finish: the EV leaves CP C or D before the
        // connection closes ([V2G2-728]).
        if (ev.iso_session != 0 && finished) {
            admit(true);
        }
        try {
            publish_passthrough_external(ctx, ev, publish_bsp_measurements);
        } catch (const std::exception& ex) {
            EVLOG_error << "EvController: exception in publish_passthrough_external kind="
                        << static_cast<int>(kind_of(ev)) << ": " << ex.what();
        } catch (...) {
            EVLOG_error << "EvController: unknown exception in publish_passthrough_external kind="
                        << static_cast<int>(kind_of(ev));
        }
    }
}

void EvCtlRuntime::on_state_timer() {
    if (fsm)
        state_timer_step(fsm, *ctx);
}

void EvCtlRuntime::state_timer_step(std::unique_ptr<fsm::v2::FSM<StateBase>>& fsm, FsmContext& ctx) {
    Event ev{StateDeadlineEvt{}};
    feed_with_fault_isolation(fsm, ctx, ev);
}

void EvCtlRuntime::tick_step(FsmContext& ctx, std::chrono::steady_clock::time_point now) {
    ramp_step(ctx, now);
    soc_step(ctx);
}

void EvCtlRuntime::on_tick() {
    if (!ctx) {
        return;
    }
    try {
        tick_step(*ctx, std::chrono::steady_clock::now());
    } catch (const std::exception& ex) {
        EVLOG_error << "EvController: exception in on_tick: " << ex.what();
    } catch (...) {
        EVLOG_error << "EvController: unknown exception in on_tick";
    }
}

void EvCtlRuntime::on_curve_timer() {
    if (!ctx) {
        return;
    }
    try {
        ctx->curve.on_timer_fire(*ctx);
    } catch (const std::exception& ex) {
        EVLOG_error << "EvController: exception in on_curve_timer: " << ex.what();
    } catch (...) {
        EVLOG_error << "EvController: unknown exception in on_curve_timer";
    }
}

void EvCtlRuntime::arm_tick(int ms) {
    tick_fd.set_timeout_ms(static_cast<long long>(ms));
}

void EvCtlRuntime::disarm_tick() {
    disarm_and_flush(tick_fd);
}

void EvCtlRuntime::arm_curve_timer(std::chrono::milliseconds ms) {
    curve_timer_fd.set_timeout_ms(ms.count());
}

void EvCtlRuntime::apply_passthrough_vars(FsmContext& ctx, const Event& ev) {
    using K = EventKind;
    switch (kind_of(ev)) {
    case K::InletLockUpdate:
        ctx.update_inlet_lock(std::get<InletLockUpdate>(ev.payload));
        break;
    case K::EvInfo:
        if (auto* p = std::get_if<EvInfoPayload>(&ev.payload)) {
            if (ctx.external_soc) {
                ctx.report_external_battery(p->ev_info.soc, p->ev_info.battery_capacity);
            }
            if (p->ev_info.present_current) {
                ctx.vars.evse_dc_present_current_a = static_cast<float>(*p->ev_info.present_current);
            }
            if (p->ev_info.present_voltage) {
                ctx.vars.dc_present_voltage_v = static_cast<float>(*p->ev_info.present_voltage);
            }
        }
        break;
    case K::SlacState:
        if (auto* p = std::get_if<SlacStatePayload>(&ev.payload)) {
            ctx.vars.slac_state = p->state;
            // A SLAC UNMATCHED is the SECC's D-LINK_TERMINATE: the link was torn
            // down (AC pause does this; DC keeps the link). Latch it so the
            // EV-initiated resume path re-matches SLAC. Cleared by SlacMatching
            // on the next MATCHED.
            if (p->state == "UNMATCHED") {
                ctx.vars.slac_unmatched = true;
            }
        }
        break;
    case K::BspMeasurement:
        if (auto* p = std::get_if<BspMeasurementPayload>(&ev.payload)) {
            ctx.vars.pwm_duty_cycle = p->cp_pwm_duty_cycle;
        }
        break;
    case K::DcEvseLimits: {
        const auto& limits = std::get<DcEvseLimitsEvt>(ev.payload);
        ctx.vars.evse_dc_limits.update(limits.current_a, limits.power_w);
        break;
    }
    case K::DcEvsePresentCurrent:
        if (auto* p = std::get_if<DcEvsePresentCurrentPayload>(&ev.payload)) {
            ctx.vars.evse_dc_present_current_a = static_cast<float>(p->current_a);
        }
        break;
    case K::IsoDcPowerOn:
        ctx.vars.dc_power_delivery = true;
        break;
    case K::IsoPowerDeliveryStopped:
        ctx.vars.dc_power_delivery = false;
        break;
    case K::DcEvsePresentVoltage:
        if (auto* p = std::get_if<DcEvsePresentVoltagePayload>(&ev.payload)) {
            ctx.vars.dc_present_voltage_v = static_cast<float>(p->voltage_v);
        }
        break;
    case K::IsoNegotiation: {
        const auto& progress = std::get<IsoNegotiationEvt>(ev.payload);
        const auto milestone = std::get_if<IsoMilestone>(&progress.value);
        const auto* selected = std::get_if<car_api::Selected>(&progress.value);
        const bool dc_protocol = milestone && *milestone == IsoMilestone::DcSessionEstablished;
        const bool established = dc_protocol || (milestone && *milestone == IsoMilestone::SessionEstablished);
        const auto& session = ctx.vars.session;
        const bool dc_only_offer = established && session && session->hlc_offer && !offers_ac(*session->hlc_offer);
        const bool selected_dc = selected && !compatible(selected->protocol, selected->service, car_api::CarInlet::AC);
        auto& dc = ctx.vars.dc_sessions_on_plug;
        if (ctx.active_car && ctx.vars.iso_session_active && (dc_protocol || dc_only_offer || selected_dc)) {
            dc.sessions.try_emplace(ev.iso_session, InletLock::DcSession::Started);
        }
        if (milestone && *milestone == IsoMilestone::SessionStopAcknowledged) {
            dc.end(ev.iso_session, InletLock::DcSession::StopAcknowledged);
        }
        break;
    }
    case K::StopSession:
        // Latch the teardown selector before the FSM feed so Stopping::enter
        // sees it however the transition into Stopping is reached.
        if (auto* p = std::get_if<StopSessionCmd>(&ev.payload)) {
            ctx.vars.abort_on_stop = p->abort;
        }
        break;
    case K::DcInletVoltage: {
        const auto& sample = std::get<DcInletVoltage>(ev.payload);
        const auto acquired_at = Everest::Date::try_from_rfc3339(sample.timestamp);
        if (acquired_at)
            ctx.observe_inlet_voltage(sample.voltage_V, ev.observed_at, acquired_at);
        break;
    }
    case K::SetPresentValues:
        // Per-field: an unset field leaves that override alone rather than
        // clearing it, so one command cannot silently drop the other value
        // back to the echoed one.
        if (auto* p = std::get_if<API_types::ev_controller::SetPresentValuesParams>(&ev.payload)) {
            if (p->present_voltage) {
                ctx.vars.present_voltage_override = p->present_voltage;
                // A simulated voltage can hold the inlet but never prove it safe.
                if (!InletLock::below_touch_voltage(*p->present_voltage))
                    ctx.observe_inlet_voltage(*p->present_voltage, ev.observed_at);
            }
            if (p->present_active_power) {
                ctx.vars.present_active_power_override = p->present_active_power;
            }
        }
        break;
    // Every EVSE AC limit of the session is kept, whatever the state, so the
    // value ChargeParameterDiscovery sent reaches Charging. Reset per session.
    case K::IsoAcMaxCurrent:
        if (ctx.vars.session) {
            ctx.note_evse_ac_max_current(std::get<IsoAcMaxCurrentEvt>(ev.payload).max_current_a);
        }
        break;
    case K::IsoAcTargetPower:
        if (ctx.vars.session) {
            ctx.note_evse_ac_target_power(std::get<IsoAcTargetPowerEvt>(ev.payload).target_power);
        }
        break;
    case K::IsoV2GFinished:
        // The V2G comm session has fully torn down. Clear the live-session
        // flag before the FSM feed so Paused::feed can release a deferred resume
        // (the SECC is now safely paused and ready for the BCB wake-up).
        ctx.vars.iso_session_active = false;
        ctx.vars.dc_power_delivery = false;
        ctx.vars.dc_sessions_on_plug.end(ev.iso_session, InletLock::DcSession::CommunicationLost);
        break;
    default:
        break;
    }
}

void EvCtlRuntime::publish_passthrough_external(FsmContext& ctx, const Event& ev, bool publish_bsp_measurements) {
    using K = EventKind;
    const auto kind = kind_of(ev);

    if (const auto iso_kind = iso_session_event_kind(ev)) {
        publish_iso_session_event(ctx, *iso_kind);
    }

    switch (kind) {
    case K::BspEvent:
        if (auto* p = std::get_if<BspEventPayload>(&ev.payload)) {
            ctx.publish_internal_bsp_event(p->bsp_event);
            ctx.publish_e2m_bsp_event(p->bsp_event);
        }
        break;
    case K::EvInfo:
        ctx.publish_internal_ev_info();
        ctx.publish_e2m_ev_info();
        break;
    case K::IsoDerNegotiated:
        ctx.publish_e2m_der_negotiated_functions(std::get<IsoDerNegotiatedEvt>(ev.payload).value);
        break;
    case K::IsoDerControl:
        ctx.publish_e2m_der_control(std::get<IsoDerControlEvt>(ev.payload).value);
        break;
    case K::IsoWeldingDetectionFailed: {
        // The session ends with its own IsoV2GFinished; this only reports why.
        const auto& failure = std::get<IsoWeldingDetectionFailedEvt>(ev.payload).failure;
        const auto message =
            fmt::format("welding detection failed after {} cycles, last voltage {}", failure.cycles,
                        failure.last_voltage_V ? fmt::format("{:g} V", *failure.last_voltage_V) : "unknown");
        ctx.publish_e2m_fault(API_types::ev_controller::FaultReport{API_types::ev_controller::FaultType::ChargerFault,
                                                                    message, std::nullopt});
        break;
    }
    case K::SlacState:
        ctx.publish_e2m_slac_state();
        break;
    case K::BspMeasurement:
        if (publish_bsp_measurements) {
            if (auto* p = std::get_if<BspMeasurementPayload>(&ev.payload)) {
                ctx.publish_e2m_bsp_measurement(*p);
            }
        }
        break;
    default:
        break;
    }
}

void EvCtlRuntime::publish_iso_session_event(FsmContext& ctx, API_types::ev_controller::IsoSessionEventKind kind) {
    API_types::ev_controller::IsoSessionEvent event{kind, std::nullopt, std::nullopt};
    if (ctx.vars.dc_present_voltage_v > 0.0f) {
        event.dc_voltage_v = ctx.vars.dc_present_voltage_v;
    }
    if (ctx.vars.evse_dc_present_current_a.has_value()) {
        event.dc_current_a = ctx.vars.evse_dc_present_current_a;
    }
    ctx.publish_e2m_iso_session_event(event);
}

void EvCtlRuntime::register_m2e_subscriptions() {
    auto tokens = setup_command_router(*this, mod);
    command_router_tokens.insert(command_router_tokens.end(), std::make_move_iterator(tokens.begin()),
                                 std::make_move_iterator(tokens.end()));
}

void EvCtlRuntime::register_peer_subscriptions() {
    setup_peer_subscriptions(*this, mod);
}

} // namespace module
