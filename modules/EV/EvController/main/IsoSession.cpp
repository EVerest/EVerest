// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "IsoSession.hpp"
#include <everest_api_types/ev_controller/codec.hpp>

#include <everest/exceptions.hpp>
#include <everest/iso15118_ev_session/session_callbacks.hpp>
#include <everest/logging.hpp>

#include <algorithm>
#include <exception>
#include <iterator>
#include <utility>

namespace module {

namespace {

namespace ev_session = everest::lib::iso15118_ev;

constexpr const char* LOG_PREFIX = "EvController";

iso15118::ev::d20::der::SaeInverterProfile load_profile(const std::string& path) {
    std::string error;
    auto profile = ev_session::load_sae_profile(path, error);
    if (not profile) {
        throw Everest::EverestConfigError("EvController: sae_inverter_profile_path '" + path +
                                          "' is invalid: " + error);
    }
    return std::move(*profile);
}

namespace api = API_types::ev_controller;
namespace selection = iso15118::ev::config;
constexpr std::pair<api::CarProtocol, iso15118::ProtocolId> protocols[] = {
    {api::CarProtocol::ISO15118_20, iso15118::ProtocolId::ISO15118_20},
    {api::CarProtocol::ISO15118_2, iso15118::ProtocolId::ISO15118_2},
    {api::CarProtocol::DIN70121, iso15118::ProtocolId::DIN70121}};

Event tagged(EventPayload payload, std::uint32_t session) {
    Event ev{std::move(payload)};
    ev.iso_session = session;
    return ev;
}

// The SIL timing tests read the write time from this line.
void log_written(const char* progress, std::chrono::steady_clock::time_point written) {
    EVLOG_info << "AC PowerDelivery " << progress << " written at "
               << std::chrono::duration_cast<std::chrono::nanoseconds>(written.time_since_epoch()).count()
               << " ns (monotonic)";
}

void log_problems(const std::vector<std::string>& problems) {
    for (const auto& problem : problems) {
        EVLOG_error << "EvController: invalid session parameter: " << problem;
    }
}

} // namespace

selection::Preferences IsoSession::preferences_for(const CarProfile& car) {
    selection::Preferences result{{}, {}, {}, {}};
    for (auto p : car.protocols) {
        for (const auto& [protocol, id] : protocols)
            if (protocol == p && offers(car, p))
                result.protocols.push_back(id);
    }
    for (auto service : car.services) {
        if (!std::any_of(car.protocols.begin(), car.protocols.end(),
                         [&](auto p) { return p != api::CarProtocol::IEC61851 && compatible(p, service, car.inlet); }))
            continue;
        result.services.push_back(ev_session::energy_service(transfer_mode(service, car.ac.phases)).value());
        using T = selection::TransferMode;
        if (service == api::CarService::AC) {
            if (car.ac.phases == 3)
                result.transfer_modes.push_back(T::AC_three_phase_core);
            result.transfer_modes.push_back(T::AC_single_phase_core);
        } else if (service == api::CarService::DC) {
            result.transfer_modes.insert(result.transfer_modes.end(),
                                         {T::DC_extended, T::DC_core, T::DC_combo_core, T::DC_unique});
        }
    }
    for (auto payment : car.payment)
        result.payment.push_back(payment == api::CarPayment::Contract ? selection::Payment::Contract
                                                                      : selection::Payment::ExternalPayment);
    return result;
}

IsoSession::IsoSession(Settings settings_, Enqueue enqueue_) :
    settings(std::move(settings_)),
    sae_profile(load_profile(settings.sae_inverter_profile_path)),
    enqueue(std::move(enqueue_)) {
    ev_session::install_logging();
}

void IsoSession::check(const Settings& settings) {
    load_profile(settings.sae_inverter_profile_path);
}

IsoSession::~IsoSession() {
    if (live) {
        live->controller->shutdown();
        live->worker.join();
    }
}

iso15118::ev::feedback::Callbacks IsoSession::make_callbacks(Live& session) {
    const auto forward = [this, id = session.id](EventPayload payload) { enqueue(tagged(std::move(payload), id)); };
    ev_session::SessionOutputs outputs;
    outputs.ev_power_ready = [forward] { forward(IsoNegotiationEvt{IsoMilestone::PowerReady}); };
    outputs.dc_power_on = [forward] { forward(IsoDcPowerOnEvt{}); };
    outputs.stop_from_charger = [forward] { forward(IsoStopFromChargerEvt{}); };
    outputs.pause_from_charger = [forward] { forward(IsoPauseFromChargerEvt{}); };
    outputs.power_delivery_stopped = [forward] { forward(IsoPowerDeliveryStoppedEvt{}); };
    outputs.dc_evse_present_limits = [forward](const auto& limits) {
        forward(DcEvseLimitsEvt{limits.current, limits.power});
    };
    outputs.dc_evse_present_values = [forward](float voltage, float current) {
        forward(DcEvsePresentVoltagePayload{voltage});
        forward(DcEvsePresentCurrentPayload{current});
    };
    outputs.welding_detection_failed = [forward](const ::types::iso15118::WeldingDetectionFailure& failure) {
        forward(IsoWeldingDetectionFailedEvt{failure});
    };
    outputs.ac_evse_max_current = [forward](float current) { forward(IsoAcMaxCurrentEvt{current}); };
    outputs.ac_evse_target_power = [forward](const ::types::iso15118::AcTargetPower& target) {
        forward(IsoAcTargetPowerEvt{target});
    };
    outputs.der_negotiated_functions = [forward](const ::types::iso15118::DerNegotiatedFunctions& functions) {
        forward(IsoDerNegotiatedEvt{functions});
    };
    outputs.der_control_received = [forward](const ::types::iso15118::DerControlReceived& received) {
        forward(IsoDerControlEvt{received});
    };
    // The worker writes it; release() reads it after the join.
    outputs.contract_installed = [&session](iso15118::ev::d2::ContractMaterial installed) {
        session.installed_contract = std::move(installed);
    };
    auto callbacks =
        ev_session::make_session_callbacks(std::move(outputs), settings.vehicle.pnc_contract_store_dir, LOG_PREFIX);
    callbacks.evse_id = [&session, forward, log = std::move(callbacks.evse_id)](const std::string& id) {
        forward(IsoNegotiationEvt{session.establishment});
        if (log)
            log(id);
    };
    callbacks.selected_protocol = [&session, forward,
                                   log = std::move(callbacks.selected_protocol)](iso15118::ProtocolId id) {
        session.establishment = id == iso15118::ProtocolId::DIN70121 ? IsoMilestone::DcSessionEstablished
                                                                     : IsoMilestone::SessionEstablished;
        if (log)
            log(id);
        forward(IsoNegotiationEvt{id == iso15118::ProtocolId::ISO15118_20 ? api::Substate::Auth20
                                                                          : api::Substate::Discovery2});
    };
    callbacks.selected = [forward](const selection::Selection& selected) {
        for (const auto& [protocol, id] : protocols) {
            if (id != selected.protocol)
                continue;
            for (auto service : {api::CarService::AC, api::CarService::DC, api::CarService::AC_BPT,
                                 api::CarService::DC_BPT, api::CarService::MCS, api::CarService::MCS_BPT,
                                 api::CarService::AC_DER_IEC, api::CarService::AC_DER_SAE}) {
                if (ev_session::energy_service(transfer_mode(service, 3)) == selected.service) {
                    forward(IsoNegotiationEvt{api::Selected{protocol, service,
                                                            selected.payment == selection::Payment::Contract
                                                                ? api::CarPayment::Contract
                                                                : api::CarPayment::EIM},
                                              selected.ac_phases});
                    return;
                }
            }
        }
    };
    callbacks.no_match = [forward](const selection::SelectionMismatch& mismatch) {
        switch (mismatch.reason) {
        case selection::Mismatch::NoCommonProtocol:
            forward(IsoNegotiationEvt{api::MismatchReason::NoCommonProtocol});
            break;
        case selection::Mismatch::NoCommonService:
            forward(IsoNegotiationEvt{api::MismatchReason::NoCommonService});
            break;
        case selection::Mismatch::NoCommonPayment:
            forward(IsoNegotiationEvt{api::MismatchReason::NoCommonPayment});
            break;
        }
    };
    callbacks.ac_voltage_out_of_range = [forward](float) { forward(IsoNegotiationEvt{IsoMilestone::VoltageRejected}); };
    callbacks.power_delivery_start_sent = [forward] {
        const auto written = std::chrono::steady_clock::now();
        forward(IsoNegotiationEvt{IsoMilestone::PowerDeliveryStartSent});
        log_written("Start", written);
    };
    // [V2G2-848] [V2G20-848]: an AC car releases CP B once PowerDelivery(Stop) is written.
    callbacks.power_delivery_stop_sent = [forward] {
        const auto written = std::chrono::steady_clock::now();
        forward(IsoPowerDeliveryStoppedEvt{});
        log_written("Stop", written);
    };
    callbacks.session_stop_acknowledged = [forward] {
        forward(IsoNegotiationEvt{IsoMilestone::SessionStopAcknowledged});
    };
    callbacks.invalid_sap = [forward] { forward(InternalFault{api::FaultType::Internal, "invalid SAP response"}); };
    callbacks.selection_phase = [forward](selection::Phase phase) {
        using P = selection::Phase;
        switch (phase) {
        case P::Auth20:
            forward(IsoNegotiationEvt{api::Substate::Auth20});
            break;
        case P::Discovery20:
            forward(IsoNegotiationEvt{api::Substate::Discovery20});
            break;
        case P::Detail20:
            forward(IsoNegotiationEvt{api::Substate::Detail20});
            break;
        case P::Discovery2:
            forward(IsoNegotiationEvt{api::Substate::Discovery2});
            break;
        case P::Payment2:
            forward(IsoNegotiationEvt{api::Substate::Payment2});
            break;
        case P::CertificateProbe:
            forward(IsoNegotiationEvt{api::Substate::CertificateProbe});
            break;
        }
    };
    return callbacks;
}

void IsoSession::configure_car(const API_types::ev_controller::CarProfile& car) {
    namespace api = API_types::ev_controller;
    auto& vehicle = settings.vehicle;
    vehicle.ac_phase_count = car.ac.phases;
    vehicle.control_mode = car.session.control_mode == api::ControlMode::Dynamic ? "Dynamic" : "Scheduled";
    vehicle.iso2_ac_ev_max_voltage_v = car.ac.nominal_voltage;
    vehicle.iso2_ac_ev_max_current_a = car.ac.max_current_a;
    vehicle.iso2_ac_ev_min_current_a = car.ac.min_current_a;
    vehicle.pnc_force_cert_install = car.session.pnc_force_cert_install;
    vehicle.der_stop_on_unsupported_functions = car.ac.der.stop_on_unsupported_functions;
    vehicle.cpd_rounds = car.ac.der.cpd_rounds;
    vehicle.der_stop_on_invalid_control = car.ac.der.stop_on_invalid_control;
    vehicle.ac_max_charge_power_w = car.ac.max_charge_power_w * car.ac.phases / 3;
    vehicle.ac_min_charge_power_w = car.ac.min_charge_power_w * car.ac.phases / 3;
    vehicle.ac_max_discharge_power_w = car.ac.max_discharge_power_w;
    vehicle.ac_min_discharge_power_w = car.ac.min_discharge_power_w;
    vehicle.dc_max_discharge_power_w = car.dc.max_discharge_power_w;
    vehicle.dc_min_discharge_power_w = car.dc.min_discharge_power_w;
    vehicle.dc_max_discharge_current_a = car.dc.max_discharge_current_a;
    std::string names;
    for (auto function : car.ac.der.iec_functions) {
        if (!names.empty())
            names += ',';
        names += nlohmann::json::parse(api::serialize(function)).get<std::string>();
    }
    std::string error;
    const auto functions = ev_session::parse_der_iec_functions(names, error);
    if (!functions)
        throw std::invalid_argument(error);
    vehicle.der_functions = *functions;
}

bool IsoSession::start_charging(const CarProfile& car, IsoStartBehaviors behaviors) {
    const auto preferences = preferences_for(car);
    if (preferences.protocols.empty() || preferences.services.empty() || preferences.payment.empty())
        return false;
    if (live) {
        if (not live->loop_returned) {
            EVLOG_warning << "EvController: an ISO 15118 session is still running; rejecting the start";
            return false;
        }
        // Its finish is queued and is dropped as stale when the loop reaches it.
        release();
    }

    // Per session: an interface that comes up later is found, and the EVCCID follows it.
    ev_session::Vehicle vehicle;
    vehicle.device = settings.device;
    if (not iso15118::ev::resolve_interface(vehicle.device)) {
        EVLOG_error << "EvController: HLC interface '" << settings.device << "' not found; rejecting the start";
        return false;
    }
    vehicle.evcc_mac = ev_session::read_interface_mac(vehicle.device);
    vehicle.protocols = preferences.protocols;
    vehicle.sae_profile = sae_profile;

    configure_car(car);
    auto config = settings.vehicle;
    config.enable_pnc =
        std::find(car.payment.begin(), car.payment.end(), api::CarPayment::Contract) != car.payment.end();
    config.iso2_ac_e_amount_wh = car.session.e_amount_wh;

    // Read per session, so a contract an earlier session stored is presented and a rotated key
    // password is used.
    ev_session::SessionFiles files;
    if (config.enable_pnc) {
        files = ev_session::make_session_files(config, ev_session::load_pnc_material(config, LOG_PREFIX),
                                               paused ? installed_contract : std::nullopt, LOG_PREFIX);
    } else {
        files.key_password = ev_session::vehicle_key_password(config);
    }

    ev_session::SessionRequest request;
    request.energy_service = preferences.services.front();
    if (!preferences.transfer_modes.empty())
        request.iso2_transfer_mode = preferences.transfer_modes.front();
    request.energy_request.energy_wh = car.session.e_amount_wh;
    if (car.session.departure_time_s > 0)
        request.energy_request.departure =
            std::chrono::steady_clock::now() + std::chrono::seconds(car.session.departure_time_s);
    request.preferences = preferences;
    request.resume = paused;
    request.has_cp_state_feedback = true;
    auto ac = ac_params;
    auto dc = dc_params;
    for (auto service : car.services) {
        const auto mode = transfer_mode(service, car.ac.phases);
        auto category = ev_session::energy_service(mode).value();
        if (std::find(preferences.services.begin(), preferences.services.end(), category) != preferences.services.end())
            ev_session::seed_session_params(config, mode, category, {}, {}, ac, dc, LOG_PREFIX);
    }
    auto ev_config = ev_session::make_ev_config(config, vehicle, request, files, pnc_without_tls_warned, LOG_PREFIX);
    ev_config.require_ac_power_permission = true;
    ev_config.params.test_ac_cpd_on_dc_offer =
        behaviors.protocol_fault == car_api::ProtocolFault::UnofferedEnergyService;
    ev_config.params.test_contract_on_eim_offer = behaviors.protocol_fault == car_api::ProtocolFault::UnofferedPayment;
    ev_config.params.test_lock_fault_in_cable_check =
        behaviors.lock_fault_report == car_api::LockFaultReport::CableCheck;
    ev_config.ac_voltage = selection::AcVoltageRange{car.ac.voltage_min, car.ac.voltage_max};
    const auto problems = ev_session::validate_session(ev_config, ac, dc);
    if (not problems.empty()) {
        log_problems(problems);
        EVLOG_error << "EvController: rejecting the start; the session parameters are invalid";
        return false;
    }

    auto next = std::make_unique<Live>();
    next->id = ++last_id;
    try {
        next->controller =
            std::make_unique<iso15118::ev::Controller>(std::move(ev_config), make_callbacks(*next), dc, ac);
    } catch (const std::exception& e) {
        EVLOG_error << "EvController: cannot start the ISO 15118 session: " << e.what();
        return false;
    }
    ac_params = ac;
    dc_params = dc;
    if (cp_c_or_d) {
        next->controller->set_cp_state(*cp_c_or_d);
    }
    next->worker = std::thread([this, session = next.get()] {
        try {
            session->controller->loop();
        } catch (const std::exception& e) {
            EVLOG_error << "EvController: ISO 15118 session failed: " << e.what();
            session->failed = true;
        } catch (...) {
            EVLOG_error << "EvController: ISO 15118 session failed (non-std exception)";
            session->failed = true;
        }
        session->loop_returned = true;
        enqueue(tagged(IsoV2GFinishedEvt{}, session->id));
    });
    live = std::move(next);
    return true;
}

void IsoSession::release() {
    // Not live from here on, whatever the rest throws.
    const auto ended = std::move(live);
    ended->worker.join();
    // A failed session leaves nothing to resume.
    paused = (ended->discard_pause or ended->failed) ? std::nullopt : ended->controller->paused_session();
    if (ended->installed_contract) {
        installed_contract = std::move(ended->installed_contract);
    }
    // Kept along a chain of pauses, so each resume presents the contract the chain installed.
    if (not paused) {
        installed_contract.reset();
    }
}

bool IsoSession::admit(std::uint32_t session, bool ended) {
    if (not live or live->id != session) {
        return false;
    }
    if (ended) {
        release();
    }
    return true;
}

void IsoSession::end(void (iso15118::ev::Controller::*action)()) {
    // A stop or abort also discards a pause: the next start would otherwise resume a session
    // the driver ended.
    paused.reset();
    installed_contract.reset();
    if (live) {
        (live->controller.get()->*action)();
        live->discard_pause = true;
    }
}

void IsoSession::set_connector_lock_fault(std::string code, std::string explanation) {
    if (live)
        live->controller->set_connector_lock_fault({std::move(code), std::move(explanation)});
}

void IsoSession::permit_ac_start() {
    if (live)
        live->controller->set_ac_power_permission(true);
}

void IsoSession::stop_charging() {
    end(&iso15118::ev::Controller::request_stop);
}

void IsoSession::emergency_shutdown() {
    end(&iso15118::ev::Controller::emergency_shutdown);
}

void IsoSession::abort_charging() {
    end(&iso15118::ev::Controller::terminate);
}

void IsoSession::pause_charging() {
    if (live) {
        live->controller->request_pause();
    }
}

void IsoSession::cp_state_changed(::types::iso15118::CpState cp_state) {
    using ::types::iso15118::CpState;
    const bool c_or_d = (cp_state == CpState::C) or (cp_state == CpState::D);
    cp_c_or_d = c_or_d;
    if (live) {
        live->controller->set_cp_state(c_or_d);
    }
    // [V2G2-737]: E or F ends a live session without SessionStop ([V2G2-728]).
    if (live and (cp_state == CpState::E or cp_state == CpState::F)) {
        end(&iso15118::ev::Controller::terminate);
    }
}

void IsoSession::set_dc_params(const ::types::iso15118::DcEvParameters& params) {
    std::vector<std::string> problems;
    const auto merged = ev_session::merge_dc_params(dc_params, params, problems);
    if (not merged) {
        log_problems(problems);
        EVLOG_error << "EvController: keeping the previous DC parameters";
        return;
    }
    dc_params = *merged;
    if (live) {
        live->controller->update_dc_params(dc_params);
    }
}

void IsoSession::update_dc_current_limits(float target, float charge_limit, float discharge_limit) {
    dc_params.target_current = target;
    dc_params.transfer_charge_current = charge_limit;
    dc_params.transfer_discharge_current = discharge_limit;
    if (live)
        live->controller->update_dc_params(dc_params);
}

void IsoSession::update_soc(float soc_pct) {
    dc_params.present_soc = soc_pct;
    dc_params.present_soc_known = true;
    if (live) {
        live->controller->update_present_soc(soc_pct);
    }
}

void IsoSession::update_present_values(const ::types::iso15118::EvPresentValues& values) {
    ev_session::apply_present_values(values, ac_params, dc_params, live ? live->controller.get() : nullptr, LOG_PREFIX);
}

} // namespace module
