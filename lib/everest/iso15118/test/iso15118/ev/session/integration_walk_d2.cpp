// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
//
// Session-level FSM-walk integration test for the ISO 15118-2 EV engine.
//
// Like integration_walk.cpp, the only input is bytes and the only output is captured frames: the
// SupportedAppProtocol handshake hands over to the -2 engine, and every following step injects a
// canned EXI-encoded -2 response and asserts the request the Session emits next. Every -2 frame
// travels under V2GTP payload type SAP (0x8001).
//

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <openssl/evp.h>
#include <openssl/pem.h>

#include <iso15118/message_2/authorization.hpp>
#include <iso15118/message_2/cable_check.hpp>
#include <iso15118/message_2/charge_parameter_discovery.hpp>
#include <iso15118/message_2/charging_status.hpp>
#include <iso15118/message_2/common_types.hpp>
#include <iso15118/message_2/current_demand.hpp>
#include <iso15118/message_2/payment_details.hpp>
#include <iso15118/message_2/payment_service_selection.hpp>
#include <iso15118/message_2/power_delivery.hpp>
#include <iso15118/message_2/pre_charge.hpp>
#include <iso15118/message_2/service_detail.hpp>
#include <iso15118/message_2/service_discovery.hpp>
#include <iso15118/message_2/session_setup.hpp>
#include <iso15118/message_2/session_stop.hpp>
#include <iso15118/message_2/type.hpp>
#include <iso15118/message_2/variant.hpp>
#include <iso15118/message_2/welding_detection.hpp>

#include <iso15118/ev/d20/control_event.hpp>
#include <iso15118/ev/params/iso2_ac.hpp>
#include <iso15118/ev/session/sap_offer.hpp>

#include <iso15118/d20/control_event.hpp>
#include <iso15118/session/config.hpp>
#include <iso15118/session/feedback.hpp>
#include <iso15118/session/iso.hpp>

#include "../../session/mock_connection.hpp"
#include "test_support.hpp"

using namespace iso15118;
using namespace std::chrono_literals;
using namespace iso15118::ev::test;

namespace {

namespace dt = message_2::datatypes;
using PT = v2gtp::PayloadType;

constexpr dt::SessionId D2_SID{0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
constexpr std::array<uint8_t, 6> EVCC_MAC{0x02, 0xDE, 0xAD, 0xBE, 0xEF, 0x01};
constexpr auto EVSE_ID = "DE*PNX*E12345";

constexpr float TARGET_VOLTAGE = 400.0f;
constexpr float TARGET_CURRENT = 100.0f;
constexpr float MAX_CHARGE_CURRENT = 150.0f;
constexpr float MAX_VOLTAGE = 900.0f;
constexpr double PRESENT_SOC = 55.0;
constexpr uint8_t SCHEDULE_TUPLE_ID = 7;

// SECC DC limits announced in ChargeParameterDiscoveryRes and asserted on the feedback.
constexpr float EVSE_MAX_VOLTAGE = 920.0f;
constexpr float EVSE_MAX_CURRENT = 200.0f;
constexpr float EVSE_MAX_POWER = 150000.0f;

// AC: nominal voltage and SECC current, whose product is the expected ac_target_power.
constexpr float AC_NOMINAL_VOLTAGE = 230.0f;
constexpr float AC_EVSE_MAX_CURRENT = 32.0f;

// The -2 engine paces requests at 100 ms.
constexpr auto MIN_REQUEST_INTERVAL = 100ms;

template <typename Msg> std::vector<uint8_t> serialize_2(const Msg& msg) {
    uint8_t buffer[2048];
    io::StreamOutputView out({buffer, sizeof(buffer)});
    const auto size = message_2::serialize(msg, out);
    return std::vector<uint8_t>(buffer, buffer + size);
}

message_2::Variant decode_2(const std::vector<uint8_t>& frame) {
    uint32_t len_be;
    std::memcpy(&len_be, frame.data() + 4, sizeof(len_be));
    return message_2::Variant{io::StreamInputView{frame.data() + io::SdpPacket::V2GTP_HEADER_SIZE, ntohl(len_be)}};
}

// One walk step: inject a -2 response frame, run until the Session emits the next request, and assert
// it decodes as ExpectedReq. `step` labels failures for localization.
template <typename ExpectedReq, typename ResponseMsg>
ExpectedReq step(SessionFixture& fx, const char* label, const ResponseMsg& response) {
    INFO("walk step: " << label);
    const auto before = fx.captured.size();
    fx.session.on_bytes_received(frame_payload(PT::SAP, serialize_2(response)));
    REQUIRE(run_reactor_until(
        fx.reactor, [&]() { return fx.captured.size() > before; }, 1s));
    auto variant = decode_2(fx.captured.back());
    const auto* request = variant.get_if<ExpectedReq>();
    REQUIRE(request != nullptr);
    return *request;
}

// Inject a -2 response the EV answers with an error stop: the session finishes and sends nothing [V2G2-728].
template <typename ResponseMsg> void closes(SessionFixture& fx, const char* label, const ResponseMsg& response) {
    INFO("walk step: " << label);
    const auto before = fx.captured.size();
    fx.session.on_bytes_received(frame_payload(PT::SAP, serialize_2(response)));
    REQUIRE(run_reactor_until(
        fx.reactor, [&]() { return fx.session.is_finished(); }, 1s));
    REQUIRE(fx.captured.size() == before);
}

template <typename Res> Res ok2(dt::ResponseCode code = dt::ResponseCode::OK) {
    Res res{};
    res.header.session_id = D2_SID;
    res.response_code = code;
    return res;
}

message_20::SupportedAppProtocolResponse sap_response(uint8_t schema_id) {
    return {message_20::SupportedAppProtocolResponse::ResponseCode::OK_SuccessfulNegotiation, schema_id};
}

ev::params::DcChargeParams walk_dc_params() {
    ev::params::DcChargeParams params{};
    params.max_charge_power = 60000.0f;
    params.max_charge_current = MAX_CHARGE_CURRENT;
    params.max_voltage = MAX_VOLTAGE;
    params.min_voltage = 200.0f;
    params.energy_capacity = 80000.0f;
    params.target_voltage = TARGET_VOLTAGE;
    params.target_current = TARGET_CURRENT;
    params.present_soc = PRESENT_SOC;
    params.present_voltage = TARGET_VOLTAGE;
    return params;
}

ev::params::EvSessionParams walk_params(dt::EnergyTransferMode mode = dt::EnergyTransferMode::DC_extended) {
    ev::params::EvSessionParams params;
    params.evcc_mac = EVCC_MAC;
    params.energy_transfer_mode = mode;
    params.preferences.transfer_modes = {mode};
    return params;
}

// A Session advertising @p supported in SAP priority order, mapping the negotiated schema id back
// through SessionOptions::offered_protocols.
std::unique_ptr<SessionFixture>
make_fixture(const std::vector<ProtocolId>& supported, ev::params::EvSessionParams params,
             message_20::datatypes::ServiceCategory service, std::optional<ProtocolId> resume = std::nullopt,
             std::optional<dt::SessionId> resumed_session_id = std::nullopt,
             ev::config::WeldingDetectionConfig welding = {}, ev::session::SessionTiming timing = {5ms, 1000ms},
             bool has_cp_state_feedback = false) {
    ev::session::SapOfferInput input;
    input.preferences.protocols = supported;
    input.preferences.services = {service};
    input.resume_protocol = resume;
    const auto offer = build_sap_offer(input);

    std::vector<message_20::SupportedAppProtocol> advertised;
    for (const auto& entry : offer) {
        advertised.push_back(entry.entry);
    }

    ev::d20::SessionOptions options;
    options.offered_protocols = offer;
    if (resumed_session_id.has_value()) {
        options.resume = ev::d20::Resume{*resumed_session_id};
    }
    options.welding_detection = welding;
    options.has_cp_state_feedback = has_cp_state_feedback;

    return std::make_unique<SessionFixture>("EVTESTID01", timing, walk_dc_params(), advertised, service,
                                            ev::params::AcChargeParams{}, default_der_control_functions(), true,
                                            std::move(options), std::move(params));
}

// start() -> SupportedAppProtocolRequest -> (SECC picks @p schema_id) -> -2 SessionSetupRequest.
message_2::SessionSetupRequest walk_sap(SessionFixture& fx, uint8_t schema_id, std::size_t offer_size) {
    fx.session.start();
    REQUIRE(run_reactor_until(
        fx.reactor, [&]() { return fx.captured.size() >= 1; }, 1s));
    auto sap_variant = decode_frame(fx.captured.back());
    const auto* sap_req = sap_variant.get_if<message_20::SupportedAppProtocolRequest>();
    REQUIRE(sap_req != nullptr);
    REQUIRE(sap_req->app_protocol.size() == offer_size);

    const auto before = fx.captured.size();
    fx.session.on_bytes_received(frame_payload(PT::SAP, serialize_msg(sap_response(schema_id))));
    REQUIRE(fx.selected_protocol == ProtocolId::ISO15118_2);
    REQUIRE(run_reactor_until(
        fx.reactor, [&]() { return fx.captured.size() > before; }, 1s));
    auto variant = decode_2(fx.captured.back());
    const auto* request = variant.get_if<message_2::SessionSetupRequest>();
    REQUIRE(request != nullptr);
    return *request;
}

message_2::SessionSetupResponse session_setup_res(dt::ResponseCode code = dt::ResponseCode::OK_NewSessionEstablished) {
    auto res = ok2<message_2::SessionSetupResponse>(code);
    res.evse_id = EVSE_ID;
    return res;
}

message_2::ServiceDiscoveryResponse service_discovery_res(dt::EnergyTransferMode mode, bool offer_contract = false) {
    auto res = ok2<message_2::ServiceDiscoveryResponse>();
    res.payment_option_list = {dt::PaymentOption::ExternalPayment};
    if (offer_contract) {
        res.payment_option_list.push_back(dt::PaymentOption::Contract);
    }
    res.charge_service.service_id = dt::CHARGE_SERVICE_ID;
    res.charge_service.service_category = dt::ServiceCategory::EVCharging;
    res.charge_service.free_service = false;
    res.charge_service.supported_energy_transfer_mode = {mode};
    return res;
}

// A Finished ChargeParameterDiscoveryRes carrying the SAScheduleList the following PowerDeliveryReq
// must reference, plus the DC limits published as dc_evse_present_limits.
message_2::ChargeParameterDiscoveryResponse dc_cpd_res() {
    auto res = ok2<message_2::ChargeParameterDiscoveryResponse>();
    res.evse_processing = dt::EVSEProcessing::Finished;

    dt::SAScheduleTuple tuple;
    tuple.sa_schedule_tuple_id = SCHEDULE_TUPLE_ID;
    dt::PMaxScheduleEntry entry;
    entry.start = 0;
    entry.p_max = dt::to_physical_value(EVSE_MAX_POWER, dt::Unit::W);
    tuple.pmax_schedule.push_back(entry);
    res.sa_schedule_list = dt::SAScheduleList{tuple};

    dt::DC_EVSEChargeParameter evse_param{};
    evse_param.dc_evse_status.status_code = dt::DC_EVSEStatusCode::EVSE_Ready;
    evse_param.evse_maximum_voltage_limit = dt::to_physical_value(EVSE_MAX_VOLTAGE, dt::Unit::V);
    evse_param.evse_maximum_current_limit = dt::to_physical_value(EVSE_MAX_CURRENT, dt::Unit::A);
    evse_param.evse_maximum_power_limit = dt::to_physical_value(EVSE_MAX_POWER, dt::Unit::W);
    evse_param.evse_minimum_voltage_limit = dt::to_physical_value(150.0f, dt::Unit::V);
    evse_param.evse_minimum_current_limit = dt::to_physical_value(0.0f, dt::Unit::A);
    evse_param.evse_peak_current_ripple = dt::to_physical_value(1.0f, dt::Unit::A);
    res.dc_evse_charge_parameter = evse_param;
    return res;
}

message_2::ChargeParameterDiscoveryResponse ac_cpd_res() {
    auto res = ok2<message_2::ChargeParameterDiscoveryResponse>();
    res.evse_processing = dt::EVSEProcessing::Finished;

    dt::SAScheduleTuple tuple;
    tuple.sa_schedule_tuple_id = SCHEDULE_TUPLE_ID;
    dt::PMaxScheduleEntry entry;
    entry.start = 0;
    entry.p_max = dt::to_physical_value(22000.0f, dt::Unit::W);
    tuple.pmax_schedule.push_back(entry);
    res.sa_schedule_list = dt::SAScheduleList{tuple};

    dt::AC_EVSEChargeParameter evse_param{};
    evse_param.evse_nominal_voltage = dt::to_physical_value(AC_NOMINAL_VOLTAGE, dt::Unit::V);
    evse_param.evse_max_current = dt::to_physical_value(AC_EVSE_MAX_CURRENT, dt::Unit::A);
    res.ac_evse_charge_parameter = evse_param;
    return res;
}

message_2::CableCheckResponse cable_check_res(dt::EVSEProcessing processing) {
    auto res = ok2<message_2::CableCheckResponse>();
    res.evse_processing = processing;
    res.dc_evse_status.status_code = dt::DC_EVSEStatusCode::EVSE_Ready;
    res.dc_evse_status.isolation_status = dt::IsolationLevel::Valid;
    return res;
}

message_2::PreChargeResponse pre_charge_res() {
    auto res = ok2<message_2::PreChargeResponse>();
    res.dc_evse_status.status_code = dt::DC_EVSEStatusCode::EVSE_Ready;
    res.evse_present_voltage = dt::to_physical_value(TARGET_VOLTAGE, dt::Unit::V);
    return res;
}

message_2::CurrentDemandResponse current_demand_res(dt::EVSENotification notification = dt::EVSENotification::None) {
    auto res = ok2<message_2::CurrentDemandResponse>();
    res.dc_evse_status.status_code = dt::DC_EVSEStatusCode::EVSE_Ready;
    res.dc_evse_status.notification = notification;
    res.evse_present_voltage = dt::to_physical_value(TARGET_VOLTAGE, dt::Unit::V);
    res.evse_present_current = dt::to_physical_value(TARGET_CURRENT, dt::Unit::A);
    res.evse_id = EVSE_ID;
    res.sa_schedule_tuple_id = SCHEDULE_TUPLE_ID;
    res.evse_maximum_voltage_limit = dt::to_physical_value(EVSE_MAX_VOLTAGE, dt::Unit::V);
    res.evse_maximum_current_limit = dt::to_physical_value(EVSE_MAX_CURRENT, dt::Unit::A);
    res.evse_maximum_power_limit = dt::to_physical_value(EVSE_MAX_POWER, dt::Unit::W);
    return res;
}

message_2::ChargingStatusResponse charging_status_res(dt::EVSENotification notification = dt::EVSENotification::None) {
    auto res = ok2<message_2::ChargingStatusResponse>();
    res.evse_id = EVSE_ID;
    res.sa_schedule_tuple_id = SCHEDULE_TUPLE_ID;
    res.evse_max_current = dt::to_physical_value(AC_EVSE_MAX_CURRENT, dt::Unit::A);
    res.ac_evse_status.notification = notification;
    return res;
}

message_2::WeldingDetectionResponse welding_detection_res() {
    auto res = ok2<message_2::WeldingDetectionResponse>();
    res.dc_evse_status.status_code = dt::DC_EVSEStatusCode::EVSE_Ready;
    res.evse_present_voltage = dt::to_physical_value(0.0f, dt::Unit::V);
    return res;
}

// SessionSetup -> ServiceDiscovery -> PaymentServiceSelection -> Authorization, EIM throughout.
void walk_eim_to_authorization(SessionFixture& fx, dt::EnergyTransferMode mode) {
    {
        const auto req =
            step<message_2::ServiceDiscoveryRequest>(fx, "SessionSetup -> ServiceDiscovery", session_setup_res());
        REQUIRE(req.header.session_id == D2_SID);
    }
    REQUIRE(fx.evse_id == EVSE_ID);

    {
        const auto req = step<message_2::PaymentServiceSelectionRequest>(
            fx, "ServiceDiscovery -> PaymentServiceSelection", service_discovery_res(mode));
        REQUIRE(req.header.session_id == D2_SID);
        REQUIRE(req.selected_payment_option == dt::PaymentOption::ExternalPayment);
        REQUIRE(req.selected_service_list.size() == 1);
        REQUIRE(req.selected_service_list[0].service_id == dt::CHARGE_SERVICE_ID);
    }

    {
        const auto req = step<message_2::AuthorizationRequest>(fx, "PaymentServiceSelection -> Authorization",
                                                               ok2<message_2::PaymentServiceSelectionResponse>());
        REQUIRE(req.header.session_id == D2_SID);
        REQUIRE_FALSE(req.gen_challenge.has_value());
    }
}

message_2::AuthorizationResponse authorization_res() {
    auto res = ok2<message_2::AuthorizationResponse>();
    res.evse_processing = dt::EVSEProcessing::Finished;
    return res;
}

// SAP through the first CurrentDemandRequest of a DC EIM session.
void walk_dc_to_current_demand(SessionFixture& fx) {
    const auto setup_req = walk_sap(fx, 2, 3);
    REQUIRE(setup_req.evcc_id == EVCC_MAC);
    REQUIRE(setup_req.header.session_id == dt::SessionId{});

    walk_eim_to_authorization(fx, dt::EnergyTransferMode::DC_extended);

    {
        const auto req = step<message_2::ChargeParameterDiscoveryRequest>(
            fx, "Authorization -> ChargeParameterDiscovery", authorization_res());
        REQUIRE(req.requested_energy_transfer_mode == dt::EnergyTransferMode::DC_extended);
        REQUIRE(req.dc_ev_charge_parameter.has_value());
        REQUIRE(req.dc_ev_charge_parameter->dc_ev_status.ev_ress_soc == static_cast<int8_t>(PRESENT_SOC));
        REQUIRE(dt::from_physical_value(req.dc_ev_charge_parameter->ev_maximum_current_limit) ==
                Catch::Approx(MAX_CHARGE_CURRENT));
        REQUIRE(dt::from_physical_value(req.dc_ev_charge_parameter->ev_maximum_voltage_limit) ==
                Catch::Approx(MAX_VOLTAGE));
    }

    REQUIRE_FALSE(fx.ev_power_ready);
    {
        const auto req = step<message_2::CableCheckRequest>(fx, "ChargeParameterDiscovery -> CableCheck", dc_cpd_res());
        REQUIRE(req.header.session_id == D2_SID);
        REQUIRE(req.dc_ev_status.ev_ready);
    }
    REQUIRE(fx.ev_power_ready);
    REQUIRE(fx.dc_present_limits.has_value());
    REQUIRE(fx.dc_present_limits->voltage == Catch::Approx(EVSE_MAX_VOLTAGE));
    REQUIRE(fx.dc_present_limits->current == Catch::Approx(EVSE_MAX_CURRENT));

    step<message_2::CableCheckRequest>(fx, "CableCheck(Ongoing) -> CableCheck",
                                       cable_check_res(dt::EVSEProcessing::Ongoing));

    {
        const auto req = step<message_2::PreChargeRequest>(fx, "CableCheck(Finished) -> PreCharge",
                                                           cable_check_res(dt::EVSEProcessing::Finished));
        REQUIRE(dt::from_physical_value(req.ev_target_voltage) == Catch::Approx(TARGET_VOLTAGE));
        REQUIRE(dt::from_physical_value(req.ev_target_current) == Catch::Approx(0.0));
    }

    REQUIRE_FALSE(fx.dc_power_on);
    {
        const auto req =
            step<message_2::PowerDeliveryRequest>(fx, "PreCharge -> PowerDelivery(Start)", pre_charge_res());
        REQUIRE(req.charge_progress == dt::ChargeProgress::Start);
        REQUIRE(req.sa_schedule_tuple_id == SCHEDULE_TUPLE_ID);
        REQUIRE(req.charging_profile.has_value());
        REQUIRE(req.dc_ev_power_delivery_parameter.has_value());
    }
    REQUIRE(fx.dc_power_on);

    {
        const auto req = step<message_2::CurrentDemandRequest>(fx, "PowerDelivery -> CurrentDemand",
                                                               ok2<message_2::PowerDeliveryResponse>());
        REQUIRE(req.header.session_id == D2_SID);
        REQUIRE(dt::from_physical_value(req.ev_target_voltage) == Catch::Approx(TARGET_VOLTAGE));
        REQUIRE(dt::from_physical_value(req.ev_target_current) == Catch::Approx(TARGET_CURRENT));
        REQUIRE(req.dc_ev_status.ev_ress_soc == static_cast<int8_t>(PRESENT_SOC));
    }
}

// PowerDelivery(Stop) -> WeldingDetection -> SessionStop -> clean finish.
void walk_dc_stop_to_finish(SessionFixture& fx, dt::ChargingSession expected_reason) {
    step<message_2::WeldingDetectionRequest>(fx, "PowerDelivery(Stop) -> WeldingDetection",
                                             ok2<message_2::PowerDeliveryResponse>());

    {
        const auto req =
            step<message_2::SessionStopRequest>(fx, "WeldingDetection -> SessionStop", welding_detection_res());
        REQUIRE(req.header.session_id == D2_SID);
        REQUIRE(req.charging_session == expected_reason);
    }

    fx.session.on_bytes_received(frame_payload(PT::SAP, serialize_2(ok2<message_2::SessionStopResponse>())));
    REQUIRE(run_reactor_until(
        fx.reactor, [&]() { return fx.session.is_finished(); }, 1s));
    REQUIRE_FALSE(fx.timed_out);
}

// A freshly generated secp256r1 private key in PEM, for the Plug & Charge signing path.
std::string make_test_ec_key_pem() {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr);
    EVP_PKEY* pkey = nullptr;
    EVP_PKEY_keygen_init(ctx);
    EVP_PKEY_CTX_set_ec_paramgen_curve_nid(ctx, NID_X9_62_prime256v1);
    EVP_PKEY_keygen(ctx, &pkey);
    EVP_PKEY_CTX_free(ctx);

    BIO* bio = BIO_new(BIO_s_mem());
    PEM_write_bio_PrivateKey(bio, pkey, nullptr, nullptr, 0, nullptr, nullptr);
    char* data = nullptr;
    const long length = BIO_get_mem_data(bio, &data);
    std::string pem(data, static_cast<size_t>(length));
    BIO_free(bio);
    EVP_PKEY_free(pkey);
    return pem;
}

} // namespace

SCENARIO("ISO15118-2 EV Session walks a DC EIM session to a graceful stop") {
    GIVEN("a Session offering ISO 15118-20 DC, ISO 15118-2 and DIN SPEC 70121") {
        auto fx = make_fixture({ProtocolId::ISO15118_20, ProtocolId::ISO15118_2, ProtocolId::DIN70121}, walk_params(),
                               message_20::datatypes::ServiceCategory::DC);

        WHEN("the SECC selects the ISO 15118-2 schema id and answers every request") {
            walk_dc_to_current_demand(*fx);

            THEN("the charge loop paces requests and a StopCharging ends the session cleanly") {
                const auto first_request = std::chrono::steady_clock::now();
                step<message_2::CurrentDemandRequest>(*fx, "CurrentDemand -> CurrentDemand", current_demand_res());
                const auto second_request = std::chrono::steady_clock::now();
                REQUIRE(second_request - first_request >= MIN_REQUEST_INTERVAL);

                fx->session.deliver_control_event(ev::d20::ControlEvent{ev::d20::StopCharging{true}});

                const auto req = step<message_2::PowerDeliveryRequest>(*fx, "CurrentDemand -> PowerDelivery(Stop)",
                                                                       current_demand_res());
                REQUIRE(req.charge_progress == dt::ChargeProgress::Stop);
                REQUIRE_FALSE(req.charging_profile.has_value());

                walk_dc_stop_to_finish(*fx, dt::ChargingSession::Terminate);
                REQUIRE(fx->power_delivery_start_count == 0);

                REQUIRE(fx->session.is_finished());
                REQUIRE_FALSE(fx->session.is_paused());
                REQUIRE(fx->session.session_id() == D2_SID);
                REQUIRE(fx->session.selected_protocol() == ProtocolId::ISO15118_2);
                REQUIRE(fx->signals.back() == ev::feedback::Signal::DLINK_TERMINATE);
            }
        }
    }
}

SCENARIO("ISO15118-2 EV Session walks an AC EIM session through the ChargingStatus loop") {
    GIVEN("an AC three-phase Session offering ISO 15118-20 AC and ISO 15118-2") {
        auto fx = make_fixture({ProtocolId::ISO15118_20, ProtocolId::ISO15118_2},
                               walk_params(dt::EnergyTransferMode::AC_three_phase_core),
                               message_20::datatypes::ServiceCategory::AC);

        WHEN("the SECC selects the ISO 15118-2 schema id") {
            // DIN SPEC 70121 is never offered for an AC service, so -2 is schema id 2 of two entries.
            const auto setup_req = walk_sap(*fx, 2, 2);
            REQUIRE(setup_req.evcc_id == EVCC_MAC);

            walk_eim_to_authorization(*fx, dt::EnergyTransferMode::AC_three_phase_core);

            THEN("the AC branch skips CableCheck and stops without WeldingDetection") {
                {
                    const auto req = step<message_2::ChargeParameterDiscoveryRequest>(
                        *fx, "Authorization -> ChargeParameterDiscovery", authorization_res());
                    REQUIRE(req.requested_energy_transfer_mode == dt::EnergyTransferMode::AC_three_phase_core);
                    REQUIRE(req.ac_ev_charge_parameter.has_value());
                    REQUIRE_FALSE(req.dc_ev_charge_parameter.has_value());
                }

                fx->defer_send_completion = true;
                {
                    const auto req = step<message_2::PowerDeliveryRequest>(
                        *fx, "ChargeParameterDiscovery -> PowerDelivery(Start)", ac_cpd_res());
                    REQUIRE(req.charge_progress == dt::ChargeProgress::Start);
                    REQUIRE(req.sa_schedule_tuple_id == SCHEDULE_TUPLE_ID);
                    REQUIRE_FALSE(req.dc_ev_power_delivery_parameter.has_value());
                }
                REQUIRE(fx->ev_power_ready);
                REQUIRE(fx->power_delivery_start_count == 0);
                fx->session.on_request_sent();
                fx->defer_send_completion = false;
                REQUIRE(fx->power_delivery_start_count == 1);

                step<message_2::ChargingStatusRequest>(*fx, "PowerDelivery -> ChargingStatus",
                                                       ok2<message_2::PowerDeliveryResponse>());

                REQUIRE_FALSE(fx->ac_target_power);
                step<message_2::ChargingStatusRequest>(*fx, "ChargingStatus -> ChargingStatus", charging_status_res());
                REQUIRE(fx->ac_target_power);

                fx->session.deliver_control_event(ev::d20::ControlEvent{ev::d20::StopCharging{true}});
                {
                    const auto req = step<message_2::PowerDeliveryRequest>(*fx, "ChargingStatus -> PowerDelivery(Stop)",
                                                                           charging_status_res());
                    REQUIRE(req.charge_progress == dt::ChargeProgress::Stop);
                }

                {
                    const auto req = step<message_2::SessionStopRequest>(*fx, "PowerDelivery(Stop) -> SessionStop",
                                                                         ok2<message_2::PowerDeliveryResponse>());
                    REQUIRE(req.charging_session == dt::ChargingSession::Terminate);
                }

                fx->session.on_bytes_received(
                    frame_payload(PT::SAP, serialize_2(ok2<message_2::SessionStopResponse>())));
                REQUIRE(run_reactor_until(
                    fx->reactor, [&]() { return fx->session.is_finished(); }, 1s));
                REQUIRE_FALSE(fx->session.is_paused());
                REQUIRE(fx->power_delivery_start_count == 1);
            }
        }
    }
}

SCENARIO("ISO15118-2 EV Session pauses and re-joins the paused session id") {
    GIVEN("a DC Session in the CurrentDemand loop") {
        auto fx = make_fixture({ProtocolId::ISO15118_20, ProtocolId::ISO15118_2, ProtocolId::DIN70121}, walk_params(),
                               message_20::datatypes::ServiceCategory::DC);
        walk_dc_to_current_demand(*fx);

        WHEN("a PauseCharging is delivered in the loop") {
            fx->session.deliver_control_event(ev::d20::ControlEvent{ev::d20::PauseCharging{true}});
            const auto req = step<message_2::PowerDeliveryRequest>(*fx, "CurrentDemand -> PowerDelivery(Stop)",
                                                                   current_demand_res());
            REQUIRE(req.charge_progress == dt::ChargeProgress::Stop);

            THEN("SessionStop requests a Pause and the session parks the session id") {
                walk_dc_stop_to_finish(*fx, dt::ChargingSession::Pause);

                REQUIRE(fx->session.is_paused());
                REQUIRE(fx->session.session_id() == D2_SID);
                REQUIRE(fx->signals.back() == ev::feedback::Signal::DLINK_PAUSE);
            }
        }
    }

    GIVEN("a second Session constructed with the paused session id and an offer constrained to -2") {
        auto fx = make_fixture({ProtocolId::ISO15118_20, ProtocolId::ISO15118_2, ProtocolId::DIN70121}, walk_params(),
                               message_20::datatypes::ServiceCategory::DC, ProtocolId::ISO15118_2, D2_SID);

        WHEN("the SECC accepts the resumed session") {
            const auto setup_req = walk_sap(*fx, 1, 1);

            THEN("SessionSetupReq carries the id and OK_OldSessionJoined is accepted") {
                REQUIRE(setup_req.header.session_id == D2_SID);
                const auto req =
                    step<message_2::ServiceDiscoveryRequest>(*fx, "SessionSetup(OldSessionJoined) -> ServiceDiscovery",
                                                             session_setup_res(dt::ResponseCode::OK_OldSessionJoined));
                REQUIRE(req.header.session_id == D2_SID);
                REQUIRE_FALSE(fx->session.is_finished());
            }
        }
    }
}

SCENARIO("ISO15118-2 EV Session follows a charger-initiated stop") {
    GIVEN("a DC Session in the CurrentDemand loop") {
        auto fx = make_fixture({ProtocolId::ISO15118_20, ProtocolId::ISO15118_2, ProtocolId::DIN70121}, walk_params(),
                               message_20::datatypes::ServiceCategory::DC);
        walk_dc_to_current_demand(*fx);

        WHEN("the SECC answers with an EVSENotification of StopCharging") {
            REQUIRE_FALSE(fx->stop_from_charger);
            const auto req =
                step<message_2::PowerDeliveryRequest>(*fx, "CurrentDemand(StopCharging) -> PowerDelivery(Stop)",
                                                      current_demand_res(dt::EVSENotification::StopCharging));

            THEN("stop_from_charger fires and the session takes the stop path") {
                REQUIRE(fx->stop_from_charger);
                REQUIRE(req.charge_progress == dt::ChargeProgress::Stop);
                walk_dc_stop_to_finish(*fx, dt::ChargingSession::Terminate);
                REQUIRE_FALSE(fx->session.is_paused());
            }
        }
    }
}

SCENARIO("ISO15118-2 EV Session runs a Plug & Charge contract session") {
    GIVEN("a DC Session preferring a pre-installed contract, over TLS") {
        auto params = walk_params();
        // A contract is only presented over a secure transport, so this walk is a TLS session; the
        // Controller sets this from the SDP response, and the fixture has no Controller.
        params.secure_transport = true;
        params.preferences.payment = {ev::config::Payment::Contract, ev::config::Payment::ExternalPayment};
        params.pnc.contract = ev::d2::ContractMaterial{
            {0x30, 0x02, 0x03}, {{0x30, 0x04}}, make_test_ec_key_pem(), std::nullopt, "DEPNXCONTRACT1"};

        auto fx = make_fixture({ProtocolId::ISO15118_20, ProtocolId::ISO15118_2, ProtocolId::DIN70121},
                               std::move(params), message_20::datatypes::ServiceCategory::DC);

        WHEN("the SECC offers Contract alongside ExternalPayment") {
            walk_sap(*fx, 2, 3);
            step<message_2::ServiceDiscoveryRequest>(*fx, "SessionSetup -> ServiceDiscovery", session_setup_res());

            const auto selection = step<message_2::PaymentServiceSelectionRequest>(
                *fx, "ServiceDiscovery -> PaymentServiceSelection",
                service_discovery_res(dt::EnergyTransferMode::DC_extended, true));

            THEN("Contract is selected, the chain is presented and the AuthorizationReq is signed") {
                REQUIRE(selection.selected_payment_option == dt::PaymentOption::Contract);

                {
                    const auto req =
                        step<message_2::PaymentDetailsRequest>(*fx, "PaymentServiceSelection -> PaymentDetails",
                                                               ok2<message_2::PaymentServiceSelectionResponse>());
                    REQUIRE(req.emaid == "DEPNXCONTRACT1");
                    REQUIRE(req.contract_certificate.size() == 3);
                    REQUIRE(req.sub_certificates.size() == 1);
                }

                constexpr dt::GenChallenge challenge{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
                auto details_res = ok2<message_2::PaymentDetailsResponse>();
                details_res.gen_challenge = challenge;
                {
                    const auto req =
                        step<message_2::AuthorizationRequest>(*fx, "PaymentDetails -> Authorization", details_res);
                    REQUIRE(req.id == "id1");
                    REQUIRE(req.gen_challenge.has_value());
                    REQUIRE(req.gen_challenge.value() == challenge);
                }

                const auto req = step<message_2::ChargeParameterDiscoveryRequest>(
                    *fx, "Authorization -> ChargeParameterDiscovery", authorization_res());
                REQUIRE(req.requested_energy_transfer_mode == dt::EnergyTransferMode::DC_extended);
            }
        }
    }
}

SCENARIO("ISO15118-2 EV Session ignores frames with a non-SAP payload type") {
    GIVEN("a Session that handed over to the ISO 15118-2 engine") {
        auto fx = make_fixture({ProtocolId::ISO15118_20, ProtocolId::ISO15118_2, ProtocolId::DIN70121}, walk_params(),
                               message_20::datatypes::ServiceCategory::DC);
        walk_sap(*fx, 2, 3);
        const auto captured_before = fx->captured.size();

        WHEN("a SessionSetupRes arrives under the ISO 15118-20 payload type") {
            fx->session.on_bytes_received(frame_payload(PT::Part20Main, serialize_2(session_setup_res())));
            REQUIRE_FALSE(run_reactor_until(
                fx->reactor, [&]() { return fx->captured.size() > captured_before; }, 200ms));

            THEN("nothing changes and the same response under SAP still advances the session") {
                REQUIRE(fx->captured.size() == captured_before);
                REQUIRE_FALSE(fx->session.is_finished());
                REQUIRE(fx->evse_id.empty());

                const auto req = step<message_2::ServiceDiscoveryRequest>(*fx, "SessionSetup -> ServiceDiscovery",
                                                                          session_setup_res());
                REQUIRE(req.header.session_id == D2_SID);
                REQUIRE_FALSE(fx->timed_out);
            }
        }
    }
}

SCENARIO("ISO15118-2 EV Session ignores a message that is not a valid response") {
    // [V2G2-440]: ignored, and the exchange goes on under the same deadline.
    GIVEN("a Session that handed over to the ISO 15118-2 engine") {
        auto fx = make_fixture({ProtocolId::ISO15118_20, ProtocolId::ISO15118_2, ProtocolId::DIN70121}, walk_params(),
                               message_20::datatypes::ServiceCategory::DC);
        walk_sap(*fx, 2, 3);
        const auto captured_before = fx->captured.size();

        const auto continues_on_valid_response = [&]() {
            REQUIRE_FALSE(fx->session.is_finished());
            REQUIRE(fx->captured.size() == captured_before);

            const auto req =
                step<message_2::ServiceDiscoveryRequest>(*fx, "SessionSetup -> ServiceDiscovery", session_setup_res());
            REQUIRE(req.header.session_id == D2_SID);
            REQUIRE_FALSE(fx->timed_out);
        };

        WHEN("a frame with a malformed V2GTP header arrives") {
            fx->session.on_bytes_received(bad_version_header());
            THEN("the SessionSetupRes still advances the session") {
                continues_on_valid_response();
            }
        }

        WHEN("an undecodable EXI payload arrives") {
            fx->session.on_bytes_received(frame_payload(PT::SAP, garbage_exi()));
            THEN("the SessionSetupRes still advances the session") {
                continues_on_valid_response();
            }
        }

        WHEN("a valid response of the wrong type arrives") {
            fx->session.on_bytes_received(frame_payload(PT::SAP, serialize_2(ok2<message_2::SessionStopResponse>())));
            THEN("the SessionSetupRes still advances the session") {
                continues_on_valid_response();
            }
        }
    }
}

SCENARIO("ISO15118-2 EV Session survives a frame larger than the old accumulator ceiling") {
    // A real ISO 15118-2 CertificateInstallationRes carries six certificates plus the
    // encrypted contract key, the DH public key, the eMAID and the XML signature, and
    // measures 4143 bytes of EXI on the wire, well past the 2048-byte inbound V2GTP
    // accumulator that rejected such a frame as malformed. Framed under a payload type
    // the -2 engine ignores, so this asserts the transport ceiling alone and not
    // message semantics.
    constexpr std::size_t CERTIFICATE_INSTALLATION_RES_PAYLOAD = 4143;

    GIVEN("a Session that handed over to the ISO 15118-2 engine") {
        auto fx = make_fixture({ProtocolId::ISO15118_20, ProtocolId::ISO15118_2, ProtocolId::DIN70121}, walk_params(),
                               message_20::datatypes::ServiceCategory::DC);
        walk_sap(*fx, 2, 3);
        const auto captured_before = fx->captured.size();

        WHEN("a frame that long arrives") {
            fx->session.on_bytes_received(
                frame_payload(PT::Part20Main, std::vector<uint8_t>(CERTIFICATE_INSTALLATION_RES_PAYLOAD, 0xAB)));

            THEN("the session is still alive and the next real response still advances it") {
                REQUIRE_FALSE(fx->session.is_finished());
                REQUIRE(fx->captured.size() == captured_before);

                const auto req = step<message_2::ServiceDiscoveryRequest>(*fx, "SessionSetup -> ServiceDiscovery",
                                                                          session_setup_res());
                REQUIRE(req.header.session_id == D2_SID);
                REQUIRE_FALSE(fx->timed_out);
            }
        }
    }
}

SCENARIO("ISO15118-2 EV Session retains the configured response timeout after a dropped frame") {
    GIVEN("a Session with a 1000 ms override against the 2000 ms -2 message timeout") {
        auto fx = make_fixture({ProtocolId::ISO15118_20, ProtocolId::ISO15118_2, ProtocolId::DIN70121}, walk_params(),
                               message_20::datatypes::ServiceCategory::DC);
        walk_sap(*fx, 2, 3);

        WHEN("a frame under a non-SAP payload type is dropped while SessionSetupRes is outstanding") {
            fx->session.on_bytes_received(frame_payload(PT::Part20Main, serialize_2(session_setup_res())));

            THEN("the watchdog fires at the override, not at the engine's table value") {
                REQUIRE_FALSE(run_reactor_until(
                    fx->reactor, [&]() { return fx->timed_out; }, 800ms));
                REQUIRE(run_reactor_until(
                    fx->reactor, [&]() { return fx->timed_out; }, 800ms));
            }
        }
    }
}

// switch_engine emplaces into the engine variant, so the old engine is destroyed before the new one
// exists. Every protocol the SAP offer carries has an engine, so what this pins is that the handover
// completes and the session goes on driving the generation the SECC chose.
SCENARIO("EV Session hands over to the DIN SPEC 70121 engine the SECC selected") {
    GIVEN("a Session offering ISO 15118-20, ISO 15118-2 and DIN SPEC 70121") {
        auto fx = make_fixture({ProtocolId::ISO15118_20, ProtocolId::ISO15118_2, ProtocolId::DIN70121}, walk_params(),
                               message_20::datatypes::ServiceCategory::DC);
        fx->session.start();
        REQUIRE(run_reactor_until(
            fx->reactor, [&]() { return fx->captured.size() >= 1; }, 1s));

        WHEN("the SECC picks the DIN SPEC 70121 schema id") {
            const auto before = fx->captured.size();
            fx->session.on_bytes_received(frame_payload(PT::SAP, serialize_msg(sap_response(3))));

            THEN("the session switches engine and sends the DIN SessionSetupReq rather than finishing") {
                REQUIRE(fx->selected_protocol == ProtocolId::DIN70121);
                REQUIRE(run_reactor_until(
                    fx->reactor, [&]() { return fx->captured.size() > before; }, 1s));
                REQUIRE_FALSE(fx->session.is_finished());
            }
        }
    }
}

// The Session owns the latches and every engine's Context refers to them, so the -2 engine reads
// what the EV latched while the -20 engine ran the SAP handshake.
SCENARIO("EV Session keeps a stop or pause latched before the handover to the ISO 15118-2 engine") {
    GIVEN("a Session offering ISO 15118-20, ISO 15118-2 and DIN SPEC 70121 with its SAP request sent") {
        auto fx = make_fixture({ProtocolId::ISO15118_20, ProtocolId::ISO15118_2, ProtocolId::DIN70121}, walk_params(),
                               message_20::datatypes::ServiceCategory::DC);
        fx->session.start();
        REQUIRE(run_reactor_until(
            fx->reactor, [&]() { return fx->captured.size() >= 1; }, 1s));

        const auto hand_over_to_d2 = [&]() {
            const auto before = fx->captured.size();
            fx->session.on_bytes_received(frame_payload(PT::SAP, serialize_msg(sap_response(2))));
            REQUIRE(fx->selected_protocol == ProtocolId::ISO15118_2);
            REQUIRE(run_reactor_until(
                fx->reactor, [&]() { return fx->captured.size() > before; }, 1s));
            REQUIRE(decode_2(fx->captured.back()).get_if<message_2::SessionSetupRequest>() != nullptr);
        };

        WHEN("the EV stops before the SECC picks ISO 15118-2") {
            fx->session.deliver_control_event(ev::d20::ControlEvent{ev::d20::StopCharging{true}});
            hand_over_to_d2();

            THEN("the -2 engine closes after SessionSetup") {
                closes(*fx, "latched stop", session_setup_res());
                REQUIRE_FALSE(fx->session.paused_session(v2gtp::Security::NO_TRANSPORT_SECURITY));
            }
        }

        WHEN("the EV pauses before the SECC picks ISO 15118-2") {
            fx->session.deliver_control_event(ev::d20::ControlEvent{ev::d20::PauseCharging{true}});
            hand_over_to_d2();

            THEN("the -2 engine closes after SessionSetup and keeps the pause") {
                closes(*fx, "latched pause", session_setup_res());
                const auto paused = fx->session.paused_session(v2gtp::Security::NO_TRANSPORT_SECURITY);
                REQUIRE(paused);
                REQUIRE_FALSE(paused->selection);
                REQUIRE_FALSE(paused->transfer_mode);
            }
        }
    }
}

SCENARIO("ISO15118-2 EV welding timeout reports failure and terminates a pending pause") {
    auto fx = make_fixture({ProtocolId::ISO15118_20, ProtocolId::ISO15118_2, ProtocolId::DIN70121}, walk_params(),
                           message_20::datatypes::ServiceCategory::DC, std::nullopt, std::nullopt, {60.0f, 20, 500ms},
                           {5ms, 1000ms});
    walk_dc_to_current_demand(*fx);
    fx->session.deliver_control_event(ev::d20::ControlEvent{ev::d20::PauseCharging{true}});
    step<message_2::PowerDeliveryRequest>(*fx, "pause -> Stop", current_demand_res());
    step<message_2::WeldingDetectionRequest>(*fx, "accepted Stop -> welding", ok2<message_2::PowerDeliveryResponse>());
    auto unsafe = welding_detection_res();
    unsafe.evse_present_voltage = dt::to_physical_value(400.0, dt::Unit::V);
    step<message_2::WeldingDetectionRequest>(*fx, "unsafe -> poll", unsafe);
    const auto before = fx->captured.size();
    int expected_cycles = 1;
    SECTION("the outstanding response never arrives") {
        REQUIRE(run_reactor_until(
            fx->reactor, [&] { return fx->session.is_finished(); }, 1500ms));
        REQUIRE(fx->captured.size() == before);
        REQUIRE(fx->welding_failures == std::vector<std::pair<float, int>>{{400.0f, 1}});
        REQUIRE(fx->timed_out_count == 1);
        REQUIRE_FALSE(fx->session.is_paused());
        return;
    }
    SECTION("the outstanding response arrives after the welding deadline") {
        REQUIRE_FALSE(run_reactor_until(
            fx->reactor, [&] { return fx->captured.size() > before; }, 450ms));
        REQUIRE(fx->welding_failures.empty());
        fx->session.on_bytes_received(frame_payload(PT::SAP, serialize_2(unsafe)));
        expected_cycles = 2;
    }
    REQUIRE(run_reactor_until(
        fx->reactor, [&] { return fx->captured.size() > before; }, 2s));
    const auto decoded = decode_2(fx->captured.back());
    const auto* request = decoded.get_if<message_2::SessionStopRequest>();
    REQUIRE(request != nullptr);
    REQUIRE(request->charging_session == dt::ChargingSession::Terminate);
    REQUIRE(fx->welding_failures == std::vector<std::pair<float, int>>{{400.0f, expected_cycles}});
    REQUIRE_FALSE(fx->timed_out);
    fx->session.on_bytes_received(frame_payload(PT::SAP, serialize_2(ok2<message_2::SessionStopResponse>())));
    REQUIRE(fx->session.is_finished());
    REQUIRE_FALSE(fx->session.is_paused());
    REQUIRE(fx->signals.back() == ev::feedback::Signal::DLINK_TERMINATE);
}

std::unique_ptr<SessionFixture> iso15118::ev::test::welding_fixture_d2() {
    auto fx = make_fixture({ProtocolId::ISO15118_20, ProtocolId::ISO15118_2, ProtocolId::DIN70121}, walk_params(),
                           message_20::datatypes::ServiceCategory::DC, std::nullopt, std::nullopt, {}, {5ms, 0ms});
    walk_dc_to_current_demand(*fx);
    fx->session.deliver_control_event(ev::d20::ControlEvent{ev::d20::PauseCharging{true}});
    step<message_2::PowerDeliveryRequest>(*fx, "pause -> Stop", current_demand_res());
    step<message_2::WeldingDetectionRequest>(*fx, "accepted Stop -> welding", ok2<message_2::PowerDeliveryResponse>());
    return fx;
}

TEST_CASE("d2_uses_first_common_transfer_mode_and_charge_id") {
    using Mode = dt::EnergyTransferMode;
    auto params = walk_params();
    const std::vector<Mode> preferred{Mode::DC_extended, Mode::AC_three_phase_core, Mode::AC_single_phase_core};
    params.preferences.transfer_modes = preferred;
    auto fx = make_fixture({ProtocolId::ISO15118_2}, params, ev::config::Service::DC);
    walk_sap(*fx, 1, 1);
    step<message_2::ServiceDiscoveryRequest>(*fx, "setup", session_setup_res());
    auto discovery = service_discovery_res(Mode::AC_single_phase_core);
    discovery.charge_service.supported_energy_transfer_mode.push_back(Mode::AC_three_phase_core);
    discovery.charge_service.service_id = 12;
    auto payment = step<message_2::PaymentServiceSelectionRequest>(*fx, "discovery", discovery);
    REQUIRE(payment.selected_service_list.front().service_id == 12);
    step<message_2::AuthorizationRequest>(*fx, "payment", ok2<message_2::PaymentServiceSelectionResponse>());
    auto cpd = step<message_2::ChargeParameterDiscoveryRequest>(*fx, "authorization", authorization_res());
    REQUIRE(cpd.requested_energy_transfer_mode == Mode::AC_three_phase_core);
    REQUIRE(cpd.ac_ev_charge_parameter);
}

TEST_CASE("A single-phase-only ISO 15118-2 offer reports one selected phase") {
    using Mode = dt::EnergyTransferMode;
    auto params = walk_params();
    params.preferences.transfer_modes = {Mode::AC_three_phase_core, Mode::AC_single_phase_core};
    auto fx = make_fixture({ProtocolId::ISO15118_2}, params, ev::config::Service::AC);
    walk_sap(*fx, 1, 1);
    step<message_2::ServiceDiscoveryRequest>(*fx, "setup", session_setup_res());
    step<message_2::PaymentServiceSelectionRequest>(*fx, "discovery",
                                                    service_discovery_res(Mode::AC_single_phase_core));
    step<message_2::AuthorizationRequest>(*fx, "payment", ok2<message_2::PaymentServiceSelectionResponse>());
    REQUIRE(fx->selections.size() == 1);
    CHECK(fx->selections.front().ac_phases == 1);
}

TEST_CASE("d2_no_service_stops_before_payment_selection") {
    auto params = walk_params();
    params.preferences.transfer_modes = {dt::EnergyTransferMode::AC_three_phase_core};
    auto fx = make_fixture({ProtocolId::ISO15118_2}, params, ev::config::Service::AC);
    walk_sap(*fx, 1, 1);
    step<message_2::ServiceDiscoveryRequest>(*fx, "setup", session_setup_res());
    closes(*fx, "no common service", service_discovery_res(dt::EnergyTransferMode::DC_extended));
    REQUIRE(fx->mismatches.size() == 1);
    REQUIRE(fx->mismatches.front().reason == ev::config::Mismatch::NoCommonService);
    REQUIRE(fx->mismatches.front().negotiated_protocol == ProtocolId::ISO15118_2);
    REQUIRE(fx->selections.empty());
}

TEST_CASE("d2_uses_first_usable_payment") {
    using P = dt::PaymentOption;
    for (const auto& preferred :
         {std::vector<P>{P::Contract, P::ExternalPayment}, std::vector<P>{P::ExternalPayment, P::Contract}}) {
        auto params = walk_params();
        params.secure_transport = true;
        params.pnc.contract = ev::d2::ContractMaterial{{0x30}, {}, make_test_ec_key_pem(), {}, "DEPNXCONTRACT1"};
        params.preferences.payment = preferred;
        auto fx = make_fixture({ProtocolId::ISO15118_2}, params, ev::config::Service::DC);
        walk_sap(*fx, 1, 1);
        step<message_2::ServiceDiscoveryRequest>(*fx, "setup", session_setup_res());
        auto selected = step<message_2::PaymentServiceSelectionRequest>(
            *fx, "discovery", service_discovery_res(dt::EnergyTransferMode::DC_extended, true));
        REQUIRE(selected.selected_payment_option == preferred.front());
    }
}

TEST_CASE("d2_contract_only_never_invents_eim") {
    auto params = walk_params();
    params.preferences.payment = {dt::PaymentOption::Contract};
    SECTION("TLS without a stored contract") {
        params.secure_transport = true;
    }
    SECTION("plaintext with a stored contract") {
        params.pnc.contract = ev::d2::ContractMaterial{{0x30}, {}, make_test_ec_key_pem(), {}, "DEPNXCONTRACT1"};
    }
    auto fx = make_fixture({ProtocolId::ISO15118_2}, params, ev::config::Service::DC);
    walk_sap(*fx, 1, 1);
    step<message_2::ServiceDiscoveryRequest>(*fx, "setup", session_setup_res());
    closes(*fx, "no usable payment", service_discovery_res(dt::EnergyTransferMode::DC_extended, true));
    REQUIRE(fx->mismatches.size() == 1);
    REQUIRE(fx->mismatches.front().reason == ev::config::Mismatch::NoCommonPayment);
    REQUIRE(fx->mismatches.front().negotiated_protocol == ProtocolId::ISO15118_2);
    REQUIRE(fx->selections.empty());
}

TEST_CASE("d2_unoffered_contract_needs_tls_or_allow_insecure_pnc") {
    auto params = walk_params();
    params.test_contract_on_eim_offer = true;
    auto expected = dt::PaymentOption::Contract;
    SECTION("plaintext") {
        expected = dt::PaymentOption::ExternalPayment;
    }
    SECTION("TLS") {
        params.secure_transport = true;
    }
    SECTION("plaintext with allow_insecure_pnc") {
        params.pnc.allow_insecure_pnc = true;
    }
    auto fx = make_fixture({ProtocolId::ISO15118_2}, params, ev::config::Service::DC);
    walk_sap(*fx, 1, 1);
    step<message_2::ServiceDiscoveryRequest>(*fx, "setup", session_setup_res());
    const auto selection = step<message_2::PaymentServiceSelectionRequest>(
        *fx, "EIM-only offer", service_discovery_res(dt::EnergyTransferMode::DC_extended));
    REQUIRE(selection.selected_payment_option == expected);
}

TEST_CASE("d2_contract_requires_usable_material_or_installation") {
    auto params = walk_params();
    params.secure_transport = true;
    params.preferences.payment = {dt::PaymentOption::Contract, dt::PaymentOption::ExternalPayment};
    bool probe = false;
    SECTION("no OEM material") {
    }
    SECTION("installation unavailable in certificate service details") {
        params.pnc.oem_prov_cert_der = {0x30};
        params.pnc.oem_prov_key_pem = make_test_ec_key_pem();
        probe = true;
    }
    auto fx = make_fixture({ProtocolId::ISO15118_2}, params, ev::config::Service::DC);
    walk_sap(*fx, 1, 1);
    step<message_2::ServiceDiscoveryRequest>(*fx, "setup", session_setup_res());
    auto offer = service_discovery_res(dt::EnergyTransferMode::DC_extended, true);
    dt::Service cert{};
    cert.service_id = dt::CERTIFICATE_SERVICE_ID;
    cert.service_category = dt::ServiceCategory::ContractCertificate;
    offer.service_list.emplace().push_back(cert);
    message_2::PaymentServiceSelectionRequest selection;
    if (probe) {
        auto request = step<message_2::ServiceDetailRequest>(*fx, "certificate service", offer);
        REQUIRE(request.service_id == dt::CERTIFICATE_SERVICE_ID);
        auto details = ok2<message_2::ServiceDetailResponse>();
        details.service_id = cert.service_id;
        selection = step<message_2::PaymentServiceSelectionRequest>(*fx, "no installation", details);
    } else {
        selection = step<message_2::PaymentServiceSelectionRequest>(*fx, "missing OEM credential", offer);
    }
    REQUIRE(selection.selected_payment_option == dt::PaymentOption::ExternalPayment);
    REQUIRE(selection.selected_service_list.size() == 1);
}

TEST_CASE("selection_feedback_follows_acceptance") {
    auto params = walk_params(dt::EnergyTransferMode::AC_single_phase_core);
    auto fx = make_fixture({ProtocolId::ISO15118_2}, params, ev::config::Service::AC);
    walk_sap(*fx, 1, 1);
    REQUIRE(fx->selections.empty());
    step<message_2::ServiceDiscoveryRequest>(*fx, "setup", session_setup_res());
    step<message_2::PaymentServiceSelectionRequest>(*fx, "discovery",
                                                    service_discovery_res(params.energy_transfer_mode));
    REQUIRE(fx->selections.empty());
    SECTION("accepted") {
        step<message_2::AuthorizationRequest>(*fx, "payment", ok2<message_2::PaymentServiceSelectionResponse>());
        REQUIRE(fx->selections.size() == 1);
        REQUIRE(fx->selections.front().protocol == ProtocolId::ISO15118_2);
        REQUIRE(fx->selections.front().service == ev::config::Service::AC);
        REQUIRE(fx->selections.front().payment == dt::PaymentOption::ExternalPayment);
    }
    SECTION("rejected") {
        fx->session.on_bytes_received(
            frame_payload(PT::SAP, serialize_2(ok2<message_2::PaymentServiceSelectionResponse>(
                                       dt::ResponseCode::FAILED_PaymentSelectionInvalid))));
        REQUIRE(fx->session.is_finished());
        REQUIRE(fx->selections.empty());
    }
}

// SessionStopReq has no DC_EVStatus, so only a CableCheckReq can report the lock fault.
TEST_CASE("d2_lock_fault_report") {
    const bool in_cable_check = GENERATE(false, true);
    const bool cable_check_waits_for_cp = GENERATE(false, true);
    CAPTURE(in_cable_check, cable_check_waits_for_cp);
    auto params = walk_params();
    params.test_lock_fault_in_cable_check = in_cable_check;
    auto fx = make_fixture({ProtocolId::ISO15118_20, ProtocolId::ISO15118_2, ProtocolId::DIN70121}, params,
                           message_20::datatypes::ServiceCategory::DC, std::nullopt, std::nullopt, {}, {5ms, 1000ms},
                           cable_check_waits_for_cp);
    walk_sap(*fx, 2, 3);
    walk_eim_to_authorization(*fx, dt::EnergyTransferMode::DC_extended);
    step<message_2::ChargeParameterDiscoveryRequest>(*fx, "Authorization -> ChargeParameterDiscovery",
                                                     authorization_res());
    const auto before = fx->captured.size();
    if (cable_check_waits_for_cp) {
        fx->session.on_bytes_received(frame_payload(PT::SAP, serialize_2(dc_cpd_res())));
        REQUIRE(run_reactor_until(
            fx->reactor, [&]() { return fx->ev_power_ready; }, 1s));
        REQUIRE(fx->captured.size() == before);
    }
    fx->session.deliver_control_event(
        ev::d20::ControlEvent{ev::d20::ConnectorLockFault{"FAILED_ChargerConnectorLockFault", {}}});
    fx->session.deliver_control_event(ev::d20::ControlEvent{ev::d20::StopCharging{true}});
    if (not cable_check_waits_for_cp) {
        fx->session.on_bytes_received(frame_payload(PT::SAP, serialize_2(dc_cpd_res())));
    }
    if (not in_cable_check) {
        REQUIRE(run_reactor_until(
            fx->reactor, [&]() { return fx->session.is_finished(); }, 1s));
        CHECK(fx->captured.size() == before);
        return;
    }
    REQUIRE(run_reactor_until(
        fx->reactor, [&]() { return fx->captured.size() > before; }, 1s));
    const auto first = decode_2(fx->captured.back());
    const auto* req = first.get_if<message_2::CableCheckRequest>();
    REQUIRE(req != nullptr);
    CHECK_FALSE(req->dc_ev_status.ev_ready);
    CHECK(req->dc_ev_status.ev_error_code == dt::DC_EVErrorCode::FAILED_ChargerConnectorLockFault);
    auto res = cable_check_res(dt::EVSEProcessing::Finished);
    SECTION("the SECC answers FAILED") {
        res.response_code = dt::ResponseCode::FAILED;
        fx->session.on_bytes_received(frame_payload(PT::SAP, serialize_2(res)));
        REQUIRE(run_reactor_until(
            fx->reactor, [&]() { return fx->session.is_finished(); }, 1s));
        CHECK(fx->captured.size() == before + 1);
    }
    SECTION("the SECC answers OK") {
        closes(*fx, "CableCheck closes", res);
    }
}

TEST_CASE("d2_lock_fault_after_an_answered_cable_check") {
    auto params = walk_params();
    params.test_lock_fault_in_cable_check = true;
    auto fx =
        make_fixture({ProtocolId::ISO15118_20, ProtocolId::ISO15118_2, ProtocolId::DIN70121}, params,
                     message_20::datatypes::ServiceCategory::DC, std::nullopt, std::nullopt, {}, {5ms, 1000ms}, false);
    walk_sap(*fx, 2, 3);
    walk_eim_to_authorization(*fx, dt::EnergyTransferMode::DC_extended);
    step<message_2::ChargeParameterDiscoveryRequest>(*fx, "Authorization -> ChargeParameterDiscovery",
                                                     authorization_res());
    step<message_2::CableCheckRequest>(*fx, "ChargeParameterDiscovery -> CableCheck", dc_cpd_res());
    step<message_2::CableCheckRequest>(*fx, "CableCheck Ongoing", cable_check_res(dt::EVSEProcessing::Ongoing));
    fx->session.deliver_control_event(
        ev::d20::ControlEvent{ev::d20::ConnectorLockFault{"FAILED_ChargerConnectorLockFault", {}}});
    fx->session.deliver_control_event(ev::d20::ControlEvent{ev::d20::StopCharging{true}});
    SECTION("the answer is Finished") {
        closes(*fx, "CableCheck closes", cable_check_res(dt::EVSEProcessing::Finished));
    }
    SECTION("the answer is Ongoing") {
        const auto req = step<message_2::CableCheckRequest>(*fx, "answer to the request sent before the fault",
                                                            cable_check_res(dt::EVSEProcessing::Ongoing));
        CHECK_FALSE(req.dc_ev_status.ev_ready);
        CHECK(req.dc_ev_status.ev_error_code == dt::DC_EVErrorCode::FAILED_ChargerConnectorLockFault);
        closes(*fx, "CableCheck closes", cable_check_res(dt::EVSEProcessing::Finished));
    }
}

TEST_CASE("d2_shutdown_ends_a_held_lock_fault") {
    const auto status = GENERATE(dt::DC_EVSEStatusCode::EVSE_Shutdown, dt::DC_EVSEStatusCode::EVSE_EmergencyShutdown);
    auto params = walk_params();
    params.test_lock_fault_in_cable_check = true;
    auto fx =
        make_fixture({ProtocolId::ISO15118_20, ProtocolId::ISO15118_2, ProtocolId::DIN70121}, params,
                     message_20::datatypes::ServiceCategory::DC, std::nullopt, std::nullopt, {}, {5ms, 1000ms}, false);
    walk_sap(*fx, 2, 3);
    walk_eim_to_authorization(*fx, dt::EnergyTransferMode::DC_extended);
    step<message_2::ChargeParameterDiscoveryRequest>(*fx, "Authorization -> ChargeParameterDiscovery",
                                                     authorization_res());
    step<message_2::CableCheckRequest>(*fx, "ChargeParameterDiscovery -> CableCheck", dc_cpd_res());
    fx->session.deliver_control_event(
        ev::d20::ControlEvent{ev::d20::ConnectorLockFault{"FAILED_ChargerConnectorLockFault", {}}});
    fx->session.deliver_control_event(ev::d20::ControlEvent{ev::d20::StopCharging{true}});
    const auto before = fx->captured.size();
    auto res = cable_check_res(dt::EVSEProcessing::Finished);
    res.dc_evse_status.status_code = status;
    fx->session.on_bytes_received(frame_payload(PT::SAP, serialize_2(res)));
    REQUIRE(run_reactor_until(
        fx->reactor, [&]() { return fx->session.is_finished(); }, 1s));
    CHECK(fx->captured.size() == before);
}

TEST_CASE("d2_charger_stop_ends_a_held_lock_fault") {
    auto params = walk_params();
    params.test_lock_fault_in_cable_check = true;
    auto fx =
        make_fixture({ProtocolId::ISO15118_20, ProtocolId::ISO15118_2, ProtocolId::DIN70121}, params,
                     message_20::datatypes::ServiceCategory::DC, std::nullopt, std::nullopt, {}, {5ms, 1000ms}, false);
    walk_sap(*fx, 2, 3);
    walk_eim_to_authorization(*fx, dt::EnergyTransferMode::DC_extended);
    step<message_2::ChargeParameterDiscoveryRequest>(*fx, "Authorization -> ChargeParameterDiscovery",
                                                     authorization_res());
    step<message_2::CableCheckRequest>(*fx, "ChargeParameterDiscovery -> CableCheck", dc_cpd_res());
    fx->session.deliver_control_event(
        ev::d20::ControlEvent{ev::d20::ConnectorLockFault{"FAILED_ChargerConnectorLockFault", {}}});
    fx->session.deliver_control_event(ev::d20::ControlEvent{ev::d20::StopCharging{true}});
    auto res = cable_check_res(dt::EVSEProcessing::Ongoing);
    res.dc_evse_status.notification = dt::EVSENotification::StopCharging;
    closes(*fx, "CableCheck closes", res);
    CHECK(fx->stop_from_charger);
}

TEST_CASE("d2_lock_fault_in_pre_charge_is_not_held") {
    auto params = walk_params();
    params.test_lock_fault_in_cable_check = true;
    auto fx =
        make_fixture({ProtocolId::ISO15118_20, ProtocolId::ISO15118_2, ProtocolId::DIN70121}, params,
                     message_20::datatypes::ServiceCategory::DC, std::nullopt, std::nullopt, {}, {5ms, 1000ms}, false);
    walk_sap(*fx, 2, 3);
    walk_eim_to_authorization(*fx, dt::EnergyTransferMode::DC_extended);
    step<message_2::ChargeParameterDiscoveryRequest>(*fx, "Authorization -> ChargeParameterDiscovery",
                                                     authorization_res());
    step<message_2::CableCheckRequest>(*fx, "ChargeParameterDiscovery -> CableCheck", dc_cpd_res());
    step<message_2::PreChargeRequest>(*fx, "CableCheck -> PreCharge", cable_check_res(dt::EVSEProcessing::Finished));
    fx->session.deliver_control_event(
        ev::d20::ControlEvent{ev::d20::ConnectorLockFault{"FAILED_ChargerConnectorLockFault", {}}});
    fx->session.deliver_control_event(ev::d20::ControlEvent{ev::d20::StopCharging{true}});
    const auto stop = step<message_2::PowerDeliveryRequest>(*fx, "PreCharge -> PowerDelivery(Stop)", pre_charge_res());
    CHECK(stop.charge_progress == dt::ChargeProgress::Stop);
    step<message_2::SessionStopRequest>(*fx, "PowerDelivery(Stop) -> SessionStop",
                                        ok2<message_2::PowerDeliveryResponse>());
}

// [V2G2-587]: the SECC rejects a SessionStopReq after PreChargeRes, so the EV stops through PowerDelivery.
TEST_CASE("d2_charger_stop_in_pre_charge_stops_through_power_delivery") {
    auto fx =
        make_fixture({ProtocolId::ISO15118_20, ProtocolId::ISO15118_2, ProtocolId::DIN70121}, walk_params(),
                     message_20::datatypes::ServiceCategory::DC, std::nullopt, std::nullopt, {}, {5ms, 1000ms}, false);
    walk_sap(*fx, 2, 3);
    walk_eim_to_authorization(*fx, dt::EnergyTransferMode::DC_extended);
    step<message_2::ChargeParameterDiscoveryRequest>(*fx, "Authorization -> ChargeParameterDiscovery",
                                                     authorization_res());
    step<message_2::CableCheckRequest>(*fx, "ChargeParameterDiscovery -> CableCheck", dc_cpd_res());
    step<message_2::PreChargeRequest>(*fx, "CableCheck -> PreCharge", cable_check_res(dt::EVSEProcessing::Finished));
    auto res = pre_charge_res();
    res.dc_evse_status.notification = dt::EVSENotification::StopCharging;
    const auto stop = step<message_2::PowerDeliveryRequest>(*fx, "PreCharge -> PowerDelivery(Stop)", res);
    CHECK(stop.charge_progress == dt::ChargeProgress::Stop);
    const auto end = step<message_2::SessionStopRequest>(*fx, "PowerDelivery(Stop) -> SessionStop",
                                                         ok2<message_2::PowerDeliveryResponse>());
    CHECK(end.charging_session == dt::ChargingSession::Terminate);
}

// [V2G2-538]: the in-tree SECC answers a SessionStopReq before PowerDeliveryReq(Start) with
// FAILED_SequenceError, so a charger stop in CableCheck ends the EV session without one and the SECC
// sees the connection end [V2G2-728] [V2G2-025].
TEST_CASE("d2_charger_stop_in_cable_check_against_the_secc_closes") {
    namespace dt20 = message_20::datatypes;
    iso15118::session::EvseSetupConfig setup{};
    setup.evse_id = EVSE_ID;
    setup.supported_protocols = {ProtocolId::ISO15118_2};
    setup.authorization_services = {dt20::Authorization::EIM};
    setup.supported_energy_services = {dt20::ServiceCategory::DC};
    setup.pre20_energy_transfer_modes = {dt::EnergyTransferMode::DC_extended};
    setup.dc_limits.voltage.max = dt20::from_float(EVSE_MAX_VOLTAGE);
    setup.dc_limits.charge_limits.current.max = dt20::from_float(EVSE_MAX_CURRENT);
    setup.dc_limits.charge_limits.power.max = dt20::from_float(EVSE_MAX_POWER);

    int out_of_sequence = 0;
    iso15118::session::feedback::Callbacks secc_callbacks{};
    secc_callbacks.signal = [](auto) {};
    secc_callbacks.request_out_of_sequence = [&out_of_sequence] { ++out_of_sequence; };
    std::optional<d20::PauseContext> pause_ctx;
    std::optional<d2::PauseContext> d2_pause_ctx;
    auto connection = std::make_unique<test::MockConnection>();
    auto* conn = connection.get();
    iso15118::Session secc{std::move(connection), iso15118::session::SessionConfig{setup}, secc_callbacks, pause_ctx,
                           d2_pause_ctx};
    conn->fire(io::ConnectionEvent::ACCEPTED);

    auto fx = make_fixture({ProtocolId::ISO15118_2}, walk_params(), message_20::datatypes::ServiceCategory::DC);
    std::vector<message_2::Type> sent;
    std::size_t delivered = 0;
    std::size_t answered = 0;
    fx->session.start();
    const auto pump = [&]() {
        for (; delivered < fx->captured.size(); ++delivered) {
            const auto& frame = fx->captured[delivered];
            if (delivered > 0) {
                sent.push_back(decode_2(frame).get_type());
                if (sent.back() == message_2::Type::AuthorizationReq) {
                    secc.push_control_event(d20::AuthorizationResponse{true});
                } else if (sent.back() == message_2::Type::CableCheckReq) {
                    secc.push_control_event(d20::CpStateChanged{d20::CpState::C});
                    secc.push_control_event(d20::StopCharging{true});
                }
            }
            conn->queue_raw(frame.data(), frame.size());
            conn->fire(io::ConnectionEvent::NEW_DATA);
        }
        secc.poll();
        if (answered < conn->written.size()) {
            fx->session.on_bytes_received({conn->written.begin() + answered, conn->written.end()});
            answered = conn->written.size();
        }
        return fx->session.is_finished();
    };
    REQUIRE(run_reactor_until(fx->reactor, pump, 5s));

    CHECK(fx->ev_power_ready);
    CHECK(fx->stop_from_charger);
    CHECK(sent.back() == message_2::Type::CableCheckReq);
    CHECK(std::find(sent.begin(), sent.end(), message_2::Type::SessionStopReq) == sent.end());
    CHECK(out_of_sequence == 0);
    REQUIRE_FALSE(secc.is_finished());

    conn->next_read_result = {false, 0, true};
    conn->fire(io::ConnectionEvent::NEW_DATA);
    secc.poll();
    CHECK(secc.is_finished());
    CHECK(out_of_sequence == 0);
}
