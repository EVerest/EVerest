// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "test_support.hpp"

#include <iso15118/ev/detail/session_options.hpp>
#include <iso15118/message/authorization.hpp>
#include <iso15118/message/authorization_setup.hpp>
#include <iso15118/message/service_detail.hpp>
#include <iso15118/message/service_discovery.hpp>
#include <iso15118/message/service_selection.hpp>
#include <iso15118/message/session_stop.hpp>

using namespace iso15118;
using namespace iso15118::ev;
using namespace iso15118::ev::test;

namespace {
using Service = config::Service;
using Payment = config::Payment;
using Auth = message_20::datatypes::Authorization;
using Code = message_20::datatypes::ResponseCode;
using PT = v2gtp::PayloadType;
const message_20::datatypes::SessionId sid{1, 2, 3, 4, 5, 6, 7, 8};

std::unique_ptr<SessionFixture> negotiate_d20(const config::EvConfig& config, uint8_t schema) {
    auto offer = ev::session::offer_for_config(config);
    std::vector<message_20::SupportedAppProtocol> entries;
    for (const auto& protocol : offer) {
        entries.push_back(protocol.entry);
    }
    auto fx = std::make_unique<SessionFixture>(
        "EVTESTID01", ev::session::SessionTiming{1ms, 500ms}, ev::params::DcChargeParams{}, entries,
        config.preferences.services.front(), ev::params::AcChargeParams{}, default_der_control_functions(), true,
        make_session_options(config, offer), config.params);
    fx->session.start();
    REQUIRE(run_reactor_until(
        fx->reactor, [&]() { return fx->captured.size() == 1; }, 1s));
    inject_then_expect<message_20::SessionSetupRequest>(
        *fx, "SAP",
        message_20::SupportedAppProtocolResponse{
            message_20::SupportedAppProtocolResponse::ResponseCode::OK_SuccessfulNegotiation, schema},
        PT::SAP);
    return fx;
}

std::unique_ptr<SessionFixture> start_d20(const config::EvConfig& config, uint8_t schema = 1) {
    auto fx = negotiate_d20(config, schema);
    auto setup = ok_res<message_20::SessionSetupResponse>(sid, Code::OK_NewSessionEstablished);
    setup.evseid = "DE*PNX*E12345";
    inject_then_expect<message_20::AuthorizationSetupRequest>(*fx, "session setup", setup, PT::Part20Main);
    return fx;
}

message_20::AuthorizationSetupResponse authorization_offer(std::initializer_list<Auth> options) {
    auto res = ok_res<message_20::AuthorizationSetupResponse>(sid);
    res.authorization_services = options;
    return res;
}

message_20::ServiceDiscoveryRequest discover(SessionFixture& fx) {
    auto auth = inject_then_expect<message_20::AuthorizationRequest>(
        fx, "authorization setup", authorization_offer({Auth::PnC, Auth::EIM}), PT::Part20Main);
    REQUIRE(auth.selected_authorization_service == Auth::EIM);
    auto accepted = ok_res<message_20::AuthorizationResponse>(sid);
    accepted.evse_processing = message_20::datatypes::Processing::Finished;
    return inject_then_expect<message_20::ServiceDiscoveryRequest>(fx, "authorization", accepted, PT::Part20Main);
}

message_20::ServiceDiscoveryResponse services(std::initializer_list<Service> offered) {
    auto res = ok_res<message_20::ServiceDiscoveryResponse>(sid);
    res.energy_transfer_service_list.clear();
    for (auto service : offered) {
        res.energy_transfer_service_list.push_back({service, false});
    }
    return res;
}
} // namespace

TEST_CASE("d20_discovery_intersects_in_car_order") {
    config::EvConfig config;
    config.preferences.services = {Service::AC, Service::DC_BPT, Service::DC};
    auto fx = start_d20(config, 2);
    const auto discovery = discover(*fx);
    REQUIRE(discovery.supported_service_ids);
    REQUIRE(discovery.supported_service_ids->size() == 2);
    REQUIRE((*discovery.supported_service_ids)[0] == message_20::to_underlying_value(Service::DC_BPT));
    REQUIRE((*discovery.supported_service_ids)[1] == message_20::to_underlying_value(Service::DC));
    const auto detail = inject_then_expect<message_20::ServiceDetailRequest>(
        *fx, "service discovery", services({Service::AC, Service::DC, Service::DC_BPT}), PT::Part20Main);
    REQUIRE(detail.service == message_20::to_underlying_value(Service::DC_BPT));
}

TEST_CASE("d20_service_miss_keeps_protocol_fixed") {
    config::EvConfig config;
    config.preferences.protocols = {ProtocolId::ISO15118_20, ProtocolId::ISO15118_2};
    auto fx = start_d20(config);
    discover(*fx);
    const auto size = fx->captured.size();
    fx->session.on_bytes_received(frame_payload(PT::Part20Main, serialize_msg(services({Service::AC}))));
    REQUIRE(fx->mismatches.size() == 1);
    REQUIRE(fx->mismatches.front().reason == config::Mismatch::NoCommonService);
    REQUIRE(fx->mismatches.front().negotiated_protocol == ProtocolId::ISO15118_20);
    REQUIRE(run_reactor_until(
        fx->reactor, [&]() { return fx->captured.size() > size; }, 1s));
    REQUIRE(decode_frame(fx->captured.back()).get_if<message_20::SessionStopRequest>());
    fx->session.on_bytes_received(
        frame_payload(PT::Part20Main, serialize_msg(ok_res<message_20::SessionStopResponse>(sid))));
    REQUIRE(fx->session.is_finished());
    REQUIRE(fx->captured.size() == size + 1);
}

TEST_CASE("d20_detail_tries_next_compatible_service") {
    config::EvConfig config;
    config.preferences.services = {Service::DC_BPT, Service::DC};
    auto fx = start_d20(config);
    discover(*fx);
    auto first = inject_then_expect<message_20::ServiceDetailRequest>(
        *fx, "discovery", services({Service::DC, Service::DC_BPT}), PT::Part20Main);
    auto detail = ok_res<message_20::ServiceDetailResponse>(sid);
    detail.service = first.service;
    detail.service_parameter_list = {message_20::datatypes::ParameterSet{3}};
    detail.service_parameter_list.front().parameter = {{"ControlMode", int32_t{73}}};
    auto next =
        inject_then_expect<message_20::ServiceDetailRequest>(*fx, "unusable parameter set", detail, PT::Part20Main);
    REQUIRE(next.service == message_20::to_underlying_value(Service::DC));
    detail.service = next.service;
    detail.service_parameter_list.front().parameter.front().value =
        static_cast<int32_t>(message_20::datatypes::ControlMode::Dynamic);
    auto selection = inject_then_expect<message_20::ServiceSelectionRequest>(*fx, "compatible parameter set", detail,
                                                                             PT::Part20Main);
    REQUIRE(selection.selected_energy_transfer_service.service_id == Service::DC);
    REQUIRE(selection.selected_energy_transfer_service.parameter_set_id == 3);
    REQUIRE(fx->mismatches.empty());
}

TEST_CASE("d20_contract_only_reports_no_common_payment") {
    config::EvConfig config;
    auto& payment = config.preferences.payment;
    payment = {Payment::Contract, Payment::ExternalPayment};
    auto offer = authorization_offer({Auth::PnC});
    SECTION("charger offers only Contract") {
    }
    SECTION("car offers only Contract") {
        payment = {Payment::Contract};
        offer = authorization_offer({Auth::EIM, Auth::PnC});
    }
    auto fx = start_d20(config);
    fx->session.on_bytes_received(frame_payload(PT::Part20Main, serialize_msg(offer)));
    REQUIRE(fx->mismatches.size() == 1);
    REQUIRE(fx->mismatches.front().reason == config::Mismatch::NoCommonPayment);
    REQUIRE(fx->mismatches.front().negotiated_protocol == ProtocolId::ISO15118_20);
    REQUIRE(run_reactor_until(
        fx->reactor, [&]() { return fx->captured.size() == 4; }, 1s));
    REQUIRE(decode_frame(fx->captured.back()).get_if<message_20::SessionStopRequest>());
}

TEST_CASE("d20_skips_contract_before_discovery") {
    config::EvConfig config;
    config.preferences.payment = {Payment::Contract, Payment::ExternalPayment};
    auto fx = start_d20(config);
    discover(*fx);
    inject_then_expect<message_20::ServiceDetailRequest>(*fx, "discovery", services({Service::DC}), PT::Part20Main);
    auto detail = ok_res<message_20::ServiceDetailResponse>(sid);
    detail.service_parameter_list.front().parameter = {{"ControlMode", int32_t{2}}};
    inject_then_expect<message_20::ServiceSelectionRequest>(*fx, "detail", detail, PT::Part20Main);
    REQUIRE(fx->selections.empty());
    inject_then_expect<message_20::DC_ChargeParameterDiscoveryRequest>(
        *fx, "selection", ok_res<message_20::ServiceSelectionResponse>(sid), PT::Part20Main);
    REQUIRE(fx->selections.size() == 1);
    REQUIRE(fx->selections.front().protocol == ProtocolId::ISO15118_20);
    REQUIRE(fx->selections.front().service == Service::DC);
    REQUIRE(fx->selections.front().payment == Payment::ExternalPayment);
}

TEST_CASE("d20_ac_checks_nominal_voltage_before_power") {
    for (int32_t voltage : {207, 253, 206, 254}) {
        CAPTURE(voltage);
        config::EvConfig config;
        config.ac_voltage = config::AcVoltageRange{207, 253};
        config.preferences.services = {Service::AC};
        auto fx = start_d20(config);
        discover(*fx);
        inject_then_expect<message_20::ServiceDetailRequest>(*fx, "discovery", services({Service::AC}), PT::Part20Main);
        auto detail = ok_res<message_20::ServiceDetailResponse>(sid);
        detail.service = message_20::to_underlying_value(Service::AC);
        detail.service_parameter_list.front().parameter = {{"ControlMode", int32_t{2}},
                                                           {"EVSENominalVoltage", voltage}};
        if (voltage < 207 || voltage > 253) {
            inject_then_expect<message_20::SessionStopRequest>(*fx, "voltage outside range", detail, PT::Part20Main);
            REQUIRE(fx->selections.empty());
            REQUIRE_FALSE(fx->ev_power_ready);
            REQUIRE(fx->outside_voltages == std::vector<float>{static_cast<float>(voltage)});
        } else {
            inject_then_expect<message_20::ServiceSelectionRequest>(*fx, "voltage at endpoint", detail, PT::Part20Main);
        }
    }
}

TEST_CASE("resume_restores_accepted_selection") {
    using Control = message_20::datatypes::ControlMode;
    config::EvConfig config;
    config.preferences.services = {Service::DC, Service::DC_BPT};
    config.resume =
        config::PausedSession{sid,
                              ProtocolId::ISO15118_20,
                              v2gtp::Security::NO_TRANSPORT_SECURITY,
                              {},
                              ev::d20::SelectedService{Service::DC_BPT, Control::Scheduled, {}, 13},
                              ISO20_DC_PROTOCOL_NAMESPACE,
                              config::Selection{ProtocolId::ISO15118_20, Service::DC_BPT, Payment::ExternalPayment}};
    auto fx = negotiate_d20(config, 1);
    REQUIRE(fx->selections.empty());
    auto setup = ok_res<message_20::SessionSetupResponse>(sid, Code::OK_OldSessionJoined);
    setup.evseid = "DE*PNX*E12345";
    SECTION("rejoined") {
        auto req =
            inject_then_expect<message_20::DC_ChargeParameterDiscoveryRequest>(*fx, "rejoin", setup, PT::Part20Main);
        REQUIRE(std::holds_alternative<message_20::datatypes::BPT_DC_CPDReqEnergyTransferMode>(req.transfer_mode));
        REQUIRE(fx->session.service_selection()->control_mode == Control::Scheduled);
        REQUIRE(fx->session.service_selection()->parameter_set_id == 13);
        REQUIRE(fx->selections.size() == 1);
        REQUIRE(fx->selections.front().service == Service::DC_BPT);
        REQUIRE(fx->selections.front().payment == Payment::ExternalPayment);
    }
    SECTION("fresh session") {
        setup.response_code = Code::OK_NewSessionEstablished;
        inject_then_expect<message_20::AuthorizationSetupRequest>(*fx, "fresh session", setup, PT::Part20Main);
        REQUIRE_FALSE(fx->session.service_selection());
        REQUIRE(fx->selections.empty());
    }
}

TEST_CASE("d20_structural_failure_and_voltage_failure_are_disjoint") {
    config::EvConfig config;
    config.ac_voltage = config::AcVoltageRange{207, 253};
    config.preferences.services = {Service::AC_BPT, Service::AC};
    auto fx = start_d20(config);
    discover(*fx);
    auto first = inject_then_expect<message_20::ServiceDetailRequest>(
        *fx, "discovery", services({Service::AC, Service::AC_BPT}), PT::Part20Main);
    auto detail = ok_res<message_20::ServiceDetailResponse>(sid);
    detail.service = first.service;
    auto& set = detail.service_parameter_list.front();
    set.parameter = {{"ControlMode", int32_t{2}}};
    SECTION("another readable set for this service has a voltage") {
        auto next = set;
        next.id = 19;
        next.parameter.push_back({"EVSENominalVoltage", int32_t{230}});
        detail.service_parameter_list.push_back(next);
        const auto selection =
            inject_then_expect<message_20::ServiceSelectionRequest>(*fx, "usable set", detail, PT::Part20Main);
        REQUIRE(selection.selected_energy_transfer_service.parameter_set_id == 19);
    }
    SECTION("no structural fit tries the next service") {
        const auto next =
            inject_then_expect<message_20::ServiceDetailRequest>(*fx, "missing voltage", detail, PT::Part20Main);
        REQUIRE(next.service == message_20::to_underlying_value(Service::AC));
    }
    SECTION("out-of-range voltage stops with another service available") {
        set.parameter.push_back({"EVSENominalVoltage", int32_t{254}});
        inject_then_expect<message_20::SessionStopRequest>(*fx, "voltage outside range", detail, PT::Part20Main);
        REQUIRE(fx->outside_voltages == std::vector<float>{254});
        REQUIRE(fx->selections.empty());
    }
}
