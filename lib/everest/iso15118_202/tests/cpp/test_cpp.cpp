// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// Tests for the C++ backend (the cpp target of codegen/targets.yaml): value types, encode/decode on top of
// the C codec.
// Usage: test_cpp <tests/vectors dir>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <everest/iso15118_202/enp_oer.hpp>
#include <everest/iso15118_202/esdp_oer.hpp>

#include "test_common.h"
#include "vectors.h"

namespace esdp = iso15118_202::esdp;
namespace enp = iso15118_202::enp;
namespace oer = iso15118_202::oer;

static const char* vec_dir;

static std::vector<std::uint8_t> load(const char* name) {
    std::vector<std::uint8_t> b(2048);
    b.resize(load_vector(vec_dir, name, b.data(), b.size()));
    return b;
}

// the content of tests/vectors/esdp_res_secc.hex, built from C++ values
static esdp::Extensions secc_response() {
    esdp::Extensions e;
    e.charging_interface =
        esdp::ChargingInterfaceExtension{esdp::ChargingInterface::iec_62196_3_ff, esdp::InterfaceType::connector_plug};

    esdp::ElectricalChargingSystemExtension ecs;
    ecs.electrical_charging_systems_list = {esdp::ElectricalChargingSystem::iec61851_23_ed2};
    ecs.control_pilot_bcb_toggle_support = {{esdp::ControlPilotBcbToggleSupport::slac_validation}};
    e.electrical_charging_system = ecs;

    esdp::Ipv6SocketTuple sock;
    sock.ipv6_address = {ADDR_FE80_1};
    sock.tcp_port = 15118;
    sock.security_profile_list = {esdp::SecurityProfile::iso_15118_20_2022};
    e.ipv6_socket = esdp::Ipv6SocketExtension{{sock}};

    esdp::SecurityProfileTuple sp;
    sp.security_profile = esdp::SecurityProfile::iso_15118_20_2022;
    sp.authorization_method_list = {esdp::AuthorizationMethod::eim, esdp::AuthorizationMethod::pnc_20};
    sp.energy_transfer_mode_tuple_list = {{esdp::EnergyTransferMode::dc, esdp::ControlMode::ev_spontaneous},
                                          {esdp::EnergyTransferMode::dc_bpt, esdp::ControlMode::evse_controlled}};
    esdp::ChargingServiceTuple t;
    t.hlc_protocol = esdp::HlcProtocol::iso_15118_20_2022;
    t.pricing_information = esdp::PricingInformation{{esdp::PricingType::absolute_pricing}};
    t.security_profile_tuple_list = {sp};
    e.charging_service = esdp::ChargingServiceExtension{{t}};

    esdp::EvseCharacteristicsExtension evse;
    evse.evse_id = "DE*PNX*E1234*1";
    evse.firmware_version = "25.10";
    e.evse_characteristics = evse;
    return e;
}

static void test_golden_roundtrip() {
    for (std::size_t i = 0; i < N_VECTORS; i++) {
        std::vector<std::uint8_t> in = load(vector_names[i]);
        std::vector<std::uint8_t> out;
        if (is_enp(vector_names[i])) {
            enp::Extensions e;
            CHECK(enp::decode(in.data(), in.size(), e) == oer::Result::ok);
            CHECK(enp::encode(e, out) == oer::Result::ok);
        } else {
            esdp::Extensions e;
            CHECK(esdp::decode(in.data(), in.size(), e) == oer::Result::ok);
            CHECK(esdp::encode(e, out) == oer::Result::ok);
        }
        CHECK(out == in);
    }
}

static void test_esdp_res_values() {
    std::vector<std::uint8_t> in = load("esdp_res_secc");
    esdp::Extensions e;
    CHECK(esdp::decode(in.data(), in.size(), e) == oer::Result::ok);
    std::fill(in.begin(), in.end(), std::uint8_t{0}); // values are copies: the buffer is no longer needed

    CHECK(e.charging_interface && e.charging_interface->charging_interface == esdp::ChargingInterface::iec_62196_3_ff);
    CHECK(e.electrical_charging_system && e.electrical_charging_system->control_pilot_bcb_toggle_support &&
          e.electrical_charging_system->control_pilot_bcb_toggle_support->at(0) ==
              esdp::ControlPilotBcbToggleSupport::slac_validation);
    CHECK(e.ipv6_socket && e.ipv6_socket->ipv6_socket_tuples_list.size() == 1);
    CHECK(e.ipv6_socket->ipv6_socket_tuples_list[0].ipv6_address[0] == 0xFE);
    CHECK(e.ipv6_socket->ipv6_socket_tuples_list[0].tcp_port == 15118);
    CHECK(e.charging_service && e.charging_service->charging_service_tuples_list.size() == 1);
    const esdp::ChargingServiceTuple& t = e.charging_service->charging_service_tuples_list[0];
    CHECK(t.hlc_protocol == esdp::HlcProtocol::iso_15118_20_2022);
    CHECK(t.pricing_information && t.pricing_information->pricing_types_list ==
                                       std::vector<esdp::PricingType>{esdp::PricingType::absolute_pricing});
    CHECK(t.security_profile_tuple_list[0].authorization_method_list.size() == 2);
    CHECK(t.security_profile_tuple_list[0].energy_transfer_mode_tuple_list[1].control_mode ==
          esdp::ControlMode::evse_controlled);
    CHECK(e.evse_characteristics && e.evse_characteristics->evse_id == "DE*PNX*E1234*1");
    CHECK(!e.evse_characteristics->model);
    CHECK(e.evse_characteristics->firmware_version == std::string("25.10"));
    CHECK(!e.tls12_info && !e.ev_characteristics);
}

static void test_encode_from_values() {
    std::vector<std::uint8_t> out;
    CHECK(esdp::encode(secc_response(), out) == oer::Result::ok);
    CHECK(out == load("esdp_res_secc"));
}

static void test_enp() {
    std::vector<std::uint8_t> in = load("enp_ev_stop_reason");
    std::vector<std::uint8_t> out;
    enp::Extensions e;
    CHECK(enp::decode(in.data(), in.size(), e) == oer::Result::ok);
    CHECK(e.ev_stop_reason == enp::EvStopReason::reached_target_soc);

    enp::Extensions built;
    built.ev_stop_reason = enp::EvStopReason::reached_target_soc;
    CHECK(enp::encode(built, out) == oer::Result::ok && out == in);

    in = load("enp_grid");
    CHECK(enp::decode(in.data(), in.size(), e) == oer::Result::ok);
    CHECK(e.evse_grid_information &&
          e.evse_grid_information->local_grid_operation_mode == enp::LocalGridOperationMode::abnormal);
    CHECK(e.grid_code_impact_level && e.grid_code_impact_level->grid_code_impact_level2_reason ==
                                          enp::GridCodeImpactLevel2Reason::l2_unintentional_island_protection);
    CHECK(!e.ev_stop_reason);
}

static void test_encode_errors() {
    std::vector<std::uint8_t> out{1, 2, 3};
    esdp::Extensions e;
    CHECK(esdp::encode(e, out) == oer::Result::value && out.empty()); // nothing to encode

    e = secc_response();
    e.electrical_charging_system->electrical_charging_systems_list.clear();
    CHECK(esdp::encode(e, out) == oer::Result::value); // SIZE (1..MAX)

    e = secc_response();
    e.evse_characteristics->evse_id.clear();
    CHECK(esdp::encode(e, out) == oer::Result::value); // UTF8String (SIZE (1..MAX))

    e = secc_response();
    e.evse_characteristics->model = std::string(70000, 'x');
    CHECK(esdp::encode(e, out) == oer::Result::value); // longer than a 16-bit length

    e = secc_response();
    e.evse_characteristics->model = std::string(300, 'x'); // long-form length, larger than 256 bytes
    CHECK(esdp::encode(e, out) == oer::Result::ok && out.size() > 300);
    esdp::Extensions back;
    CHECK(esdp::decode(out.data(), out.size(), back) == oer::Result::ok &&
          back.evse_characteristics->model == e.evse_characteristics->model);
}

static void test_decode_errors() {
    std::vector<std::uint8_t> in = load("esdp_res_secc");
    esdp::Extensions e = secc_response();
    CHECK(esdp::decode(in.data(), in.size() - 1, e) != oer::Result::ok);
    CHECK(!e.charging_interface && !e.evse_characteristics); // empty on error
}

// no size limits: long lists, nested ones included, round-trip in both directions
static void test_long_lists() {
    const std::uint8_t msg[] = {NINE_ECS_MSG};
    esdp::Extensions e;
    CHECK(esdp::decode(msg, sizeof(msg), e) == oer::Result::ok);
    CHECK(e.electrical_charging_system && e.electrical_charging_system->electrical_charging_systems_list.size() == 9);
    CHECK(e.charging_interface);

    e = secc_response();
    auto& tuples = e.charging_service->charging_service_tuples_list;
    tuples.assign(100, tuples.front());
    for (auto& t : tuples) {
        auto& modes = t.security_profile_tuple_list.front().energy_transfer_mode_tuple_list;
        modes.assign(50, modes.front());
    }
    e.electrical_charging_system->electrical_charging_systems_list.assign(
        300, esdp::ElectricalChargingSystem::iec61851_1_ed2);
    std::vector<std::uint8_t> out;
    esdp::Extensions back;
    CHECK(esdp::encode(e, out) == oer::Result::ok && out.size() > 10000);
    CHECK(esdp::decode(out.data(), out.size(), back) == oer::Result::ok);
    CHECK(back.charging_service->charging_service_tuples_list.size() == 100);
    CHECK(back.charging_service->charging_service_tuples_list[99]
              .security_profile_tuple_list[0]
              .energy_transfer_mode_tuple_list.size() == 50);
    CHECK(back.electrical_charging_system->electrical_charging_systems_list.size() == 300);
    std::vector<std::uint8_t> again;
    CHECK(esdp::encode(back, again) == oer::Result::ok && again == out);
}

static void test_unknown_enum_values() {
    const std::uint8_t short_form[] = {0x00, 0x01, 0x01, 0x00, CI_ID, 0x03, 0x00, 0x63, 0x01};            // 99
    const std::uint8_t long_form[] = {0x00, 0x01, 0x01, 0x00, CI_ID, 0x05, 0x00, 0x82, 0x01, 0x2C, 0x01}; // 300
    std::vector<std::uint8_t> out;
    esdp::Extensions e;
    CHECK(esdp::decode(short_form, sizeof(short_form), e) == oer::Result::ok);
    CHECK(static_cast<int>(e.charging_interface->charging_interface) == 99); // kept, re-encodable
    CHECK(esdp::encode(e, out) == oer::Result::ok &&
          out == std::vector<std::uint8_t>(short_form, short_form + sizeof(short_form)));
    CHECK(esdp::decode(long_form, sizeof(long_form), e) == oer::Result::ok);
    CHECK(static_cast<std::uint8_t>(e.charging_interface->charging_interface) == oer::enum_unknown);
    CHECK(esdp::encode(e, out) == oer::Result::value); // the original value is unknown
}

int main(int argc, char** argv) {
    vec_dir = argc > 1 ? argv[1] : "tests/vectors";
    test_golden_roundtrip();
    test_esdp_res_values();
    test_encode_from_values();
    test_enp();
    test_encode_errors();
    test_decode_errors();
    test_long_lists();
    test_unknown_enum_values();
    return check_summary("test_cpp");
}
