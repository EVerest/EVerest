// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "evse_managerImpl.hpp"
#include <utils/date.hpp>

#include <date/date.h>
#include <date/tz.h>
#include <utils/date.hpp>

#include <everest_api_types/telemetry/json_codec.hpp>
#include <fmt/format.h>

#include "SessionLog.hpp"
#include "energy_transfer_modes.hpp"

namespace module {

namespace evse {

namespace {
constexpr std::chrono::milliseconds RESET_MARK_FLUSH_TIMEOUT{5000};
constexpr std::chrono::milliseconds STOP_REQUEST_FLUSH_TIMEOUT{2000};
} // namespace

bool str_to_bool(const std::string& data) {
    if (data == "true") {
        return true;
    }
    return false;
}

void evse_managerImpl::publish_control_telemetry(const ControlStatus& status_snapshot) {
    if (!this->mod->info.telemetry_enabled) {
        return;
    }
    const nlohmann::json payload = status_snapshot;
    Everest::TelemetryMap telemetry;
    for (const auto& [key, value] : payload.items()) {
        telemetry.emplace(key, value);
    }
    this->mod->telemetry.publish("Evse", "control", telemetry);
}

void evse_managerImpl::update_control_telemetry(const std::function<void(ControlStatus&)>& update_fn) {
    ControlStatus snapshot;
    {
        auto control_status_handle = control_status.handle();
        update_fn(*control_status_handle);
        snapshot = *control_status_handle;
    }

    publish_control_telemetry(snapshot);
}

void evse_managerImpl::init() {
    if (const auto mapping = get_mapping(); mapping.has_value() and mapping->evse != mod->config.connector_id) {
        EVLOG_warning << "The 3-tier mapping of this EvseManager (" << mapping.value()
                      << ") does not match its connector_id config parameter (" << mod->config.connector_id
                      << "). Both identify the EVSE within the charging station and should be equal.";
    }

    limits.nr_of_phases_available = 1;
    limits.max_current = 0.;

    mod->signalNrOfPhasesAvailable.connect([this](const int n) {
        if (n >= 1 && n <= 3) {
            limits.nr_of_phases_available = n;
            publish_limits(limits);
        }
    });

    // Interface to Node-RED debug UI
    if (mod->config.enable_nodered_interface) {
        mod->mqtt.subscribe(fmt::format("everest_external/nodered/{}/cmd/enable", mod->config.connector_id),
                            [&charger = mod->charger](const std::string& data) {
                                charger->enable_disable(0, {types::evse_manager::Enable_source::LocalAPI,
                                                            types::evse_manager::Enable_state::Enable, 100});
                            });

        mod->mqtt.subscribe(fmt::format("everest_external/nodered/{}/cmd/disable", mod->config.connector_id),
                            [&charger = mod->charger](const std::string& data) {
                                charger->enable_disable(0, {types::evse_manager::Enable_source::LocalAPI,
                                                            types::evse_manager::Enable_state::Disable, 100});
                            });

        mod->mqtt.subscribe(
            fmt::format("everest_external/nodered/{}/cmd/switch_three_phases_while_charging", mod->config.connector_id),
            [&charger = mod->charger](const std::string& data) {
                charger->switch_three_phases_while_charging(str_to_bool(data));
            });

        mod->mqtt.subscribe(fmt::format("everest_external/nodered/{}/cmd/pause_charging", mod->config.connector_id),
                            [&charger = mod->charger](const std::string& data) { charger->pause_charging(); });

        mod->mqtt.subscribe(fmt::format("everest_external/nodered/{}/cmd/resume_charging", mod->config.connector_id),
                            [&charger = mod->charger](const std::string& data) { charger->resume_charging(); });
    }
    // /Interface to Node-RED debug UI

    if (mod->r_powermeter_billing().size() > 0) {
        mod->r_powermeter_billing()[0]->subscribe_powermeter([this](const types::powermeter::Powermeter& p) {
            // Republish data on proxy powermeter struct
            publish_powermeter(p);
        });
        mod->r_powermeter_billing()[0]->subscribe_public_key_ocmf([this](const std::string& public_key_ocmf) {
            // Republish data on proxy powermeter public_key_ocmf
            publish_powermeter_public_key_ocmf(public_key_ocmf);
        });
    }
}

void evse_managerImpl::ready() {

    // publish evse id at least once
    publish_evse_id(mod->config.evse_id);

    update_control_telemetry([this](ControlStatus& status) {
        status.contract_payment_enabled = mod->config.payment_enable_contract;
        status.free_charging_enabled = mod->config.disable_authentication;
    });

    mod->error_handling->signal_error.connect([this](ErrorHandlingEvents event) {
        if (event == ErrorHandlingEvents::ForceErrorShutdown) {
            update_control_telemetry([](ControlStatus& status) { status.error_stop = true; });
        }
    });

    mod->r_bsp->subscribe_telemetry([this](types::evse_board_support::Telemetry telemetry) {
        // external Nodered interface
        if (mod->config.enable_nodered_interface) {
            mod->mqtt.publish(fmt::format("everest_external/nodered/{}/state/temperature", mod->config.connector_id),
                              telemetry.evse_temperature_C);
        }
        // external Nodered interface
        publish_telemetry(telemetry);
    });

    // The module code generates the reservation events and we merely publish them here
    mod->signalReservationEvent.connect([this](types::evse_manager::SessionEvent j) {
        j.uuid.clear(); // Reservation is not part of a session
        publish_session_event(j);
    });

    mod->charger->signal_session_started_event.connect(
        [this](const types::evse_manager::StartSessionReason& start_reason,
               const std::optional<types::authorization::ProvidedIdToken>& provided_id_token) {
            types::evse_manager::SessionEvent se;
            se.event = types::evse_manager::SessionEventEnum::SessionStarted;
            this->mod->selected_protocol = "IEC61851-1";
            types::evse_manager::SessionStarted session_started;

            se.timestamp = Everest::Date::to_rfc3339(date::utc_clock::now());
            session_started.meter_value = mod->get_latest_powermeter_data_billing();

            if (mod->config.disable_authentication &&
                start_reason == types::evse_manager::StartSessionReason::EVConnected) {

                // Free service, authorize immediately in a separate thread (to avoid dead lock with charger state
                // machine, this signal handler runs in state machine context)
                std::thread authorize_thread([this]() {
                    types::authorization::ProvidedIdToken provided_token;
                    provided_token.authorization_type = types::authorization::AuthorizationType::RFID;
                    provided_token.id_token = {"FREESERVICE", types::authorization::IdTokenType::Local};
                    provided_token.prevalidated = true;
                    mod->charger->authorize(true, provided_token,
                                            {types::authorization::AuthorizationStatus::Accepted});
                    mod->charger_was_authorized();
                });
                authorize_thread.detach();
            }

            session_started.reason = start_reason;
            const auto session_uuid = this->mod->charger->get_session_id();
            session_started.meter_value = mod->get_latest_powermeter_data_billing();
            session_started.id_tag = provided_id_token;
            session_started.reservation_id = mod->get_reservation_id_to_report();

            const auto logging_path = session_log.startSession(
                mod->config.logfile_suffix == "session_uuid" ? session_uuid : mod->config.logfile_suffix);

            if (logging_path.has_value()) {
                session_started.logging_path = logging_path.value().string();
            }
            session_log.evse(false, fmt::format("Session Started: {}",
                                                types::evse_manager::start_session_reason_to_string(start_reason)));

            mod->telemetry.publish("session", "events",
                                   {
                                       {"timestamp", Everest::Date::to_rfc3339(date::utc_clock::now())},
                                       {"type", "session_started"},
                                       {"session_id", session_uuid},
                                       {"reason", types::evse_manager::start_session_reason_to_string(start_reason)},
                                   });

            se.session_started = session_started;
            se.uuid = session_uuid;
            publish_session_event(se);
        });

    mod->charger->signal_transaction_started_event.connect([this](
                                                               const types::authorization::ProvidedIdToken& id_token) {
        types::evse_manager::SessionEvent se;
        se.event = types::evse_manager::SessionEventEnum::TransactionStarted;
        types::evse_manager::TransactionStarted transaction_started;
        se.timestamp = Everest::Date::to_rfc3339(date::utc_clock::now());

        transaction_started.meter_value = mod->get_latest_powermeter_data_billing();
        transaction_started.signed_meter_value = mod->charger->get_start_signed_meter_value();

        transaction_started.reservation_id = mod->get_reservation_id_to_report();
        if (mod->is_reserved()) {
            mod->cancel_reservation(false); // this allows OCPP1.6 to not move back to available.
        }

        transaction_started.id_tag = id_token;
        mod->store->set_start_meter_value(transaction_started.meter_value);

        double energy_import = transaction_started.meter_value.energy_Wh_import.total;

        session_log.evse(false, fmt::format("Transaction Started ({} kWh)", energy_import / 1000.));
        const auto session_uuid = this->mod->charger->get_session_id();

        Everest::TelemetryMap telemetry_data = {
            {"timestamp", Everest::Date::to_rfc3339(date::utc_clock::now())},
            {"type", "transaction_started"},
            {"session_id", session_uuid},
            {"energy_counter_import_wh", transaction_started.meter_value.energy_Wh_import.total},
            {"id_tag", transaction_started.id_tag.id_token.value}};

        if (transaction_started.meter_value.energy_Wh_export.has_value()) {
            telemetry_data["energy_counter_export_wh"] = transaction_started.meter_value.energy_Wh_export.value().total;
        }
        mod->telemetry.publish("session", "events", telemetry_data);

        se.transaction_started.emplace(transaction_started);
        se.uuid = session_uuid;
        publish_session_event(se);

        update_control_telemetry([](ControlStatus& status) {
            status.authorisation_finished = true;
            status.normal_stop = false;
            status.error_stop = false;
            status.emergency_stop = false;
        });
    });

    mod->charger->signal_transaction_finished_event.connect(
        [this](const types::evse_manager::StopTransactionReason& finished_reason,
               std::optional<types::authorization::ProvidedIdToken> finish_token) {
            types::evse_manager::SessionEvent se;

            se.event = types::evse_manager::SessionEventEnum::TransactionFinished;
            // a session started meanwhile keeps its protocol and session log
            const bool previous_run = mod->charger->is_finishing_unresumed_transaction();
            if (not previous_run) {
                this->mod->selected_protocol = "Unknown";
            }
            types::evse_manager::TransactionFinished transaction_finished;

            se.timestamp = Everest::Date::to_rfc3339(date::utc_clock::now());
            if (previous_run) {
                se.timestamp = mod->charger->get_unresumed_transaction_end_time().value_or(se.timestamp);
            }

            transaction_finished.meter_value = mod->get_latest_powermeter_data_billing();

            transaction_finished.reason.emplace(finished_reason);
            transaction_finished.id_tag = finish_token;

            double energy_import = transaction_finished.meter_value.energy_Wh_import.total;

            if (not previous_run) {
                session_log.evse(false,
                                 fmt::format("Transaction Finished: {} ({} kWh)",
                                             types::evse_manager::stop_transaction_reason_to_string(finished_reason),
                                             energy_import / 1000.));
            }
            const auto session_uuid = this->mod->charger->get_session_id();
            Everest::TelemetryMap telemetry_data = {
                {"timestamp", Everest::Date::to_rfc3339(date::utc_clock::now())},
                {"type", "transaction_finished"},
                {"session_id", session_uuid},
                {"energy_counter_import_wh", energy_import},
                {"reason", types::evse_manager::stop_transaction_reason_to_string(finished_reason)}};

            if (transaction_finished.meter_value.energy_Wh_export.has_value()) {
                telemetry_data["energy_counter_export_wh"] =
                    transaction_finished.meter_value.energy_Wh_export.value().total;
            }

            transaction_finished.start_signed_meter_value = mod->charger->get_start_signed_meter_value();
            transaction_finished.signed_meter_value = mod->charger->get_stop_signed_meter_value();
            mod->telemetry.publish("session", "events", telemetry_data);

            se.transaction_finished.emplace(transaction_finished);
            se.uuid = session_uuid;

            publish_session_event(se);

            switch (finished_reason) {
            case types::evse_manager::StopTransactionReason::EmergencyStop:
                update_control_telemetry([](ControlStatus& status) { status.emergency_stop = true; });
                break;
            case types::evse_manager::StopTransactionReason::GroundFault:
            case types::evse_manager::StopTransactionReason::OvercurrentFault:
            case types::evse_manager::StopTransactionReason::PowerQuality:
            case types::evse_manager::StopTransactionReason::Timeout:
            case types::evse_manager::StopTransactionReason::PowerLoss:
                update_control_telemetry([](ControlStatus& status) { status.error_stop = true; });
                break;
            default:
                update_control_telemetry([](ControlStatus& status) { status.normal_stop = true; });
                break;
            }
        });

    mod->charger->signal_charging_paused_evse_event.connect(
        [this](types::evse_manager::ChargingPausedEVSEReasons reason) {
            types::evse_manager::SessionEvent se;

            se.event = types::evse_manager::SessionEventEnum::ChargingPausedEVSE;
            se.timestamp = Everest::Date::to_rfc3339(date::utc_clock::now());

            const auto session_uuid = this->mod->charger->get_session_id();

            types::evse_manager::ChargingStateChangedEvent charging_state_changed_event;
            charging_state_changed_event.meter_value = mod->get_latest_powermeter_data_billing();
            se.charging_state_changed_event = charging_state_changed_event;

            se.uuid = session_uuid;

            se.charging_paused_evse = reason;

            publish_session_event(se);
        });

    mod->charger->signal_simple_event.connect([this](const types::evse_manager::SessionEventEnum& e) {
        types::evse_manager::SessionEvent se;

        se.event = e;
        se.timestamp = Everest::Date::to_rfc3339(date::utc_clock::now());

        const auto session_uuid = this->mod->charger->get_session_id();
        if (e == types::evse_manager::SessionEventEnum::SessionFinished) {
            types::evse_manager::SessionFinished session_finished;
            session_finished.meter_value = mod->get_latest_powermeter_data_billing();
            se.session_finished = session_finished;
            session_log.evse(false, fmt::format("Session Finished"));
            session_log.stopSession();
            mod->telemetry.publish("session", "events",
                                   {{"timestamp", Everest::Date::to_rfc3339(date::utc_clock::now())},
                                    {"type", "session_finished"},
                                    {"session_id", session_uuid}});
        } else if (e == types::evse_manager::SessionEventEnum::Enabled or
                   e == types::evse_manager::SessionEventEnum::Disabled) {
            if (connector_status_changed) {
                se.connector_id = 1;
            }

            // Add source information (Who initiated this state change)
            se.source = mod->charger->get_last_enable_disable_source();
        } else if (e == types::evse_manager::SessionEventEnum::ChargingPausedEV or
                   e == types::evse_manager::SessionEventEnum::ChargingPausedEVSE or
                   e == types::evse_manager::SessionEventEnum::ChargingStarted) {
            types::evse_manager::ChargingStateChangedEvent charging_state_changed_event;
            charging_state_changed_event.meter_value = mod->get_latest_powermeter_data_billing();
            se.charging_state_changed_event = charging_state_changed_event;
        } else if (e == types::evse_manager::SessionEventEnum::Authorized or
                   e == types::evse_manager::SessionEventEnum::Deauthorized) {
            types::evse_manager::AuthorizationEvent authorization_event;
            authorization_event.meter_value = mod->get_latest_powermeter_data_billing();
            se.authorization_event = authorization_event;
        }

        se.uuid = session_uuid;

        publish_session_event(se);

        if (e == types::evse_manager::SessionEventEnum::Authorized) {
            update_control_telemetry([](ControlStatus& status) { status.authorisation_finished = true; });
        } else if (e == types::evse_manager::SessionEventEnum::Deauthorized ||
                   e == types::evse_manager::SessionEventEnum::AuthRequired) {
            update_control_telemetry([](ControlStatus& status) { status.authorisation_finished = false; });
        }

        if (e == types::evse_manager::SessionEventEnum::SessionFinished) {
            this->mod->selected_protocol = "Unknown";
        }

        // Cancel reservations if charger is disabled
        if (mod->is_reserved() and e == types::evse_manager::SessionEventEnum::Disabled) {
            mod->cancel_reservation(true);
        }

        publish_selected_protocol(this->mod->selected_protocol);
    });

    mod->charger->signal_session_resumed_event.connect([this](const std::string& session_id) {
        types::evse_manager::SessionEvent session_event;
        session_event.uuid = session_id;
        session_event.timestamp = Everest::Date::to_rfc3339(date::utc_clock::now());
        session_event.event = types::evse_manager::SessionEventEnum::SessionResumed;
        publish_session_event(session_event);
    });

    mod->charger->signal_transaction_resumed_event.connect([this](const StoredTransaction& transaction,
                                                                  bool paused_by_evse,
                                                                  const InterruptedMeterTransaction& interrupted) {
        const auto session_uuid = mod->charger->get_session_id();
        types::evse_manager::SessionEvent session_event;
        session_event.uuid = session_uuid;
        // The start of the original transaction, so consumers report its real start time
        session_event.timestamp =
            transaction.transaction_started_at.value_or(Everest::Date::to_rfc3339(date::utc_clock::now()));
        session_event.event = types::evse_manager::SessionEventEnum::TransactionResumed;

        const auto transaction_resumed =
            to_transaction_resumed(transaction, mod->get_latest_powermeter_data_billing(), paused_by_evse, interrupted);
        session_event.transaction_resumed = transaction_resumed;

        // the resumed transaction replaces SessionStarted, which starts the session log and sets the protocol
        this->mod->selected_protocol = "IEC61851-1";
        publish_selected_protocol(this->mod->selected_protocol);
        session_log.startSession(mod->config.logfile_suffix == "session_uuid" ? session_uuid
                                                                              : mod->config.logfile_suffix);
        session_log.evse(false, "Transaction Resumed");

        Everest::TelemetryMap telemetry_data = {
            {"timestamp", Everest::Date::to_rfc3339(date::utc_clock::now())},
            {"type", "transaction_resumed"},
            {"session_id", session_uuid},
            {"energy_counter_import_wh", transaction_resumed.start_meter_value.energy_Wh_import.total}};
        mod->telemetry.publish("session", "events", telemetry_data);

        publish_session_event(session_event);

        update_control_telemetry([](ControlStatus& status) {
            status.authorisation_finished = true;
            status.normal_stop = false;
            status.error_stop = false;
            status.emergency_stop = false;
        });
    });

    // Note: Deprecated. Only kept for Node red compatibility, will be removed in the future
    // Legacy external mqtt pubs
    mod->charger->signal_max_current.connect([this](float c) {
        if (mod->config.enable_nodered_interface) {
            mod->mqtt.publish(fmt::format("everest_external/nodered/{}/state/max_current", mod->config.connector_id),
                              c);
        }

        limits.uuid = mod->info.id;
        limits.max_current = c;
        publish_limits(limits);
    });

    if (mod->config.enable_nodered_interface) {
        mod->charger->signal_state.connect([this](Charger::EvseState s) {
            mod->mqtt.publish(fmt::format("everest_external/nodered/{}/state/state_string", mod->config.connector_id),
                              mod->charger->evse_state_to_string(s));
            mod->mqtt.publish(fmt::format("everest_external/nodered/{}/state/state", mod->config.connector_id),
                              static_cast<int>(s));
        });
    }
}

types::evse_manager::Evse evse_managerImpl::handle_get_evse() {
    types::evse_manager::Evse evse;
    evse.id = this->mod->config.connector_id;
    evse.evse_id = this->mod->config.evse_id;
    evse.evse_id_din = this->mod->config.evse_id_din;

    std::vector<types::evse_manager::Connector> connectors;
    types::evse_manager::Connector connector;
    // EvseManager currently only supports a single connector with id: 1;
    connector.id = 1;
    connector.type = mod->connector_type;
    // Both static: settled in init(), so a consumer building before any session, or before
    // asynchronously published capabilities arrive, still gets a real answer.
    connector.charge_mode =
        mod->config.charge_mode == "DC" ? types::evse_manager::ChargeMode::DC : types::evse_manager::ChargeMode::AC;
    connector.hlc_capable = mod->is_hlc_enabled();

    connectors.push_back(connector);
    evse.connectors = connectors;
    return evse;
}

bool evse_managerImpl::handle_enable_disable(int& connector_id, types::evse_manager::EnableDisableSource& cmd_source) {
    connector_status_changed = connector_id != 0;
    return mod->charger->enable_disable(connector_id, cmd_source);
};

void evse_managerImpl::handle_authorize_response(types::authorization::ProvidedIdToken& provided_token,
                                                 types::authorization::ValidationResult& validation_result) {
    const auto pnc = provided_token.authorization_type == types::authorization::AuthorizationType::PlugAndCharge;

    if (validation_result.authorization_status == types::authorization::AuthorizationStatus::Accepted) {

        if (this->mod->get_hlc_waiting_for_auth_pnc() && !pnc) {
            EVLOG_info
                << "EvseManager received Authorization other than PnC while waiting for PnC. This has no effect.";
            return;
        }

        if (validation_result.reservation_id.has_value()) {
            EVLOG_debug << "Use reservation id " << validation_result.reservation_id.value() << " for this session";
            // A reservation by connector type is only bound to this evse once authorization matches it, and the EV
            // may already be plugged in, so it is recorded whatever the session state.
            mod->use_reservation(validation_result.reservation_id.value());
        }
        if (!this->mod->charger->authorize(true, provided_token, validation_result)) {
            if (validation_result.reservation_id.has_value()) {
                // Auth consumed the reservation for this token, so it ends here although no session uses it.
                mod->cancel_reservation(true);
            }
            return;
        }
        mod->charger_was_authorized();
    } else if (pnc) {
        // we only send authorization responses to the HLC for PnC rejections. In case of EIM we could
        // still receive a successfull authorization later and therefore we don't inform the HLC
        this->mod->r_hlc[0]->call_authorization_response(
            validation_result.authorization_status,
            validation_result.certificate_status.value_or(types::authorization::CertificateStatus::Accepted));
    }
};

void evse_managerImpl::handle_withdraw_authorization() {
    // reservation_id might have been stored when reserved id token has been authorized, but timed out, so
    //  we can consider the reservation as consumed
    if (mod->charger->get_authorized_eim() and mod->is_reserved()) {
        mod->cancel_reservation(true);
    }
    this->mod->charger->deauthorize();
};

bool evse_managerImpl::handle_reserve(types::evse_manager::ReserveRequest& request) {
    return mod->reserve(request, true);
};

void evse_managerImpl::handle_cancel_reservation() {
    mod->cancel_reservation(true);
};

bool evse_managerImpl::handle_pause_charging() {
    return mod->charger->pause_charging();
};

bool evse_managerImpl::handle_resume_charging() {
    return mod->charger->resume_charging();
};

bool evse_managerImpl::handle_stop_transaction(types::evse_manager::StopTransactionRequest& request) {
    const bool stopping = mod->charger->cancel_transaction(request);
    // a reset may follow straight after, before the transaction has ended
    if (stopping and mod->store != nullptr and not mod->store->flush(STOP_REQUEST_FLUSH_TIMEOUT)) {
        EVLOG_warning << "The stop request is not in storage yet; after a restart the transaction may be resumed";
    }
    return stopping;
};

bool evse_managerImpl::handle_prepare_resume_after_reset(bool& allow_energy_transfer) {
    if (not mod->charger->prepare_resume_after_reset(allow_energy_transfer)) {
        return false;
    }
    // the reset follows straight after, so the mark has to be in storage
    if (mod->store != nullptr and not mod->store->flush(RESET_MARK_FLUSH_TIMEOUT)) {
        EVLOG_warning << "The transaction could not be stored in time to be kept for resumption after the reset";
        mod->charger->cancel_resume_after_reset();
        return false;
    }
    // OCPP 2.1 B13.FR.20: the lock opens once the relays are off; the connector is locked again when the transaction
    // resumes
    if (not mod->r_connector_lock.empty()) {
        mod->bsp->connector_force_unlock();
    }
    return true;
};

void evse_managerImpl::handle_cancel_resume_after_reset() {
    mod->charger->cancel_resume_after_reset();
};

void evse_managerImpl::handle_set_transaction_resumption_policy(bool& allow_resumption, bool& allow_energy_transfer,
                                                                int& max_outage_s, int& random_delay_range_s) {
    ResumptionPolicy policy;
    policy.allow_resumption = allow_resumption;
    policy.allow_energy_transfer = allow_energy_transfer;
    policy.max_outage = std::chrono::seconds(std::max(max_outage_s, 0));
    policy.random_delay_range = std::chrono::seconds(std::max(random_delay_range_s, 0));
    mod->charger->set_transaction_resumption_policy(policy);
};

bool evse_managerImpl::handle_external_ready_to_start_charging() {
    if (mod->config.external_ready_to_start_charging) {
        EVLOG_info << "Received external ready to start charging command.";
        mod->ready_to_start_charging();
        return true;
    } else {
        EVLOG_warning
            << "Ignoring external ready to start charging command, this could be a configuration issue. Please check "
               "if 'external_ready_to_start_charging' is set to true if you want to use this feature.";
    }

    return false;
}

bool evse_managerImpl::handle_force_unlock(int& connector_id) {
    if (not mod->r_connector_lock.empty()) {
        types::evse_manager::StopTransactionRequest request;
        request.reason = types::evse_manager::StopTransactionReason::UnlockCommand;
        mod->charger->cancel_transaction(request);
        mod->bsp->connector_force_unlock();
        return true;
    }
    return false;
};

void evse_managerImpl::handle_set_plug_and_charge_configuration(
    types::evse_manager::PlugAndChargeConfiguration& plug_and_charge_configuration) {
    if (plug_and_charge_configuration.pnc_enabled.has_value()) {
        mod->set_pnc_enabled(plug_and_charge_configuration.pnc_enabled.value());
    }
    if (plug_and_charge_configuration.central_contract_validation_allowed.has_value()) {
        mod->set_central_contract_validation_allowed(
            plug_and_charge_configuration.central_contract_validation_allowed.value());
    }
    if (plug_and_charge_configuration.contract_certificate_installation_enabled.has_value()) {
        mod->set_contract_certificate_installation_enabled(
            plug_and_charge_configuration.contract_certificate_installation_enabled.value());
    }
}

types::evse_manager::UpdateAllowedEnergyTransferModesResult
evse_managerImpl::handle_update_allowed_energy_transfer_modes(
    std::vector<types::iso15118::EnergyTransferMode>& allowed_energy_transfer_modes) {
    if (not mod->is_hlc_enabled()) {
        return types::evse_manager::UpdateAllowedEnergyTransferModesResult::NoHlc;
    }

    const auto filtered_energy_transfer_modes =
        filter_allowed_energy_transfers(allowed_energy_transfer_modes, mod->connector_type);

    // check whether at least one mode has survived our filtering
    if (filtered_energy_transfer_modes.empty()) {
        return types::evse_manager::UpdateAllowedEnergyTransferModesResult::IncompatibleEnergyTransfer;
    }

    mod->apply_allowed_energy_transfers(filtered_energy_transfer_modes);
    return types::evse_manager::UpdateAllowedEnergyTransferModesResult::Accepted;
}

types::evse_manager::SetDerAvailableResult evse_managerImpl::handle_set_der_available(bool& available) {
    if (not mod->is_hlc_enabled()) {
        return types::evse_manager::SetDerAvailableResult::NoHlc;
    }
    mod->der_available.store(available);
    if (mod->config.charge_mode == "AC") {
        mod->recompute_and_publish_supported_ac_energy_transfers();
    }
    return types::evse_manager::SetDerAvailableResult::Accepted;
}

} // namespace evse
} // namespace module
