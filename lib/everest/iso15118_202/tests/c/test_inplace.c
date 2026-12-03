// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// Unit tests for scan + read in place: typed accessors on the golden vectors and on special
// encodings (duplicates, additions, unknown enums), oversized lists (still read completely in
// place) and empty lists. Validation is ext202_scan, tested with extract in test_unit.c.
// Usage: test_inplace <tests/vectors dir>
#include <stdio.h>
#include <string.h>

#include "enp_oer.h"
#include "esdp_oer.h"
#include "test_common.h"
#include "vectors.h"

static const char* vec_dir;
static uint8_t in[2048];



static void test_esdp_res_accessors(void) {
    static const uint8_t addr[16] = {ADDR_FE80_1};
    size_t n = load_vector(vec_dir, "esdp_res_secc", in, sizeof(in));
    ext202_msg_t m;
    esdp_charging_interface_extension_ref_t ci;
    esdp_electrical_charging_system_extension_ref_t ecs;
    esdp_ipv6_socket_tuple_ref_t sock;
    esdp_charging_service_tuple_ref_t t;
    esdp_security_profile_tuple_ref_t sp;
    esdp_energy_transfer_mode_tuple_ref_t etm;
    esdp_evse_characteristics_extension_ref_t evse;
    oer_ref_t l;

    CHECK(esdp_scan(in, n, &m) == OER_OK);
    CHECK(m.present == (ESDP_EXT_CHARGING_INTERFACE | ESDP_EXT_ELECTRICAL_CHARGING_SYSTEM | ESDP_EXT_IPV6_SOCKET |
                            ESDP_EXT_CHARGING_SERVICE | ESDP_EXT_EVSE_CHARACTERISTICS));

    ci = esdp_msg_charging_interface(&m);
    CHECK(esdp_charging_interface_charging_interface(&ci) == ESDP_CHARGING_INTERFACE_IEC_62196_3_FF);
    CHECK(esdp_charging_interface_interface_type(&ci) == ESDP_INTERFACE_TYPE_CONNECTOR_PLUG);

    ecs = esdp_msg_electrical_charging_system(&m);
    l = esdp_electrical_charging_system_electrical_charging_systems_list(&ecs);
    CHECK(l.left == 1 && oer_ref_uint(&l) == ESDP_ELECTRICAL_CHARGING_SYSTEM_IEC61851_23_ED2);
    esdp_next(&l);
    CHECK(l.p == NULL);
    CHECK(esdp_electrical_charging_system_has_control_pilot_bcb_toggle_support(&ecs));

    sock = esdp_ipv6_socket_ipv6_socket_tuples_list(&(esdp_ipv6_socket_extension_ref_t){esdp_msg_ipv6_socket(&m).r});
    CHECK(sock.r.left == 1);
    CHECK(memcmp(esdp_ipv6_socket_tuple_ipv6_address(&sock), addr, 16) == 0);
    CHECK(esdp_ipv6_socket_tuple_tcp_port(&sock) == 15118);

    {
        esdp_charging_service_extension_ref_t cs = esdp_msg_charging_service(&m);
        esdp_pricing_information_ref_t pi;
        t = esdp_charging_service_charging_service_tuples_list(&cs);
        CHECK(t.r.left == 1);
        CHECK(esdp_charging_service_tuple_hlc_protocol(&t) == ESDP_HLC_PROTOCOL_ISO_15118_20_2022);
        CHECK(esdp_charging_service_tuple_has_pricing_information(&t));
        pi = esdp_charging_service_tuple_pricing_information(&t);
        l = esdp_pricing_information_pricing_types_list(&pi);
        CHECK(oer_ref_uint(&l) == ESDP_PRICING_TYPE_ABSOLUTE_PRICING);
    }
    sp = esdp_charging_service_tuple_security_profile_tuple_list(&t);
    CHECK(esdp_security_profile_tuple_security_profile(&sp) == ESDP_SECURITY_PROFILE_ISO_15118_20_2022);
    l = esdp_security_profile_tuple_authorization_method_list(&sp);
    CHECK(l.left == 2);
    esdp_next(&l);
    CHECK(oer_ref_uint(&l) == ESDP_AUTHORIZATION_METHOD_PNC_20);
    etm = esdp_security_profile_tuple_energy_transfer_mode_tuple_list(&sp);
    CHECK(etm.r.left == 2);
    esdp_next(&etm.r);
    CHECK(esdp_energy_transfer_mode_tuple_energy_transfer_mode(&etm) == ESDP_ENERGY_TRANSFER_MODE_DC_BPT);
    CHECK(esdp_energy_transfer_mode_tuple_control_mode(&etm) == ESDP_CONTROL_MODE_EVSE_CONTROLLED);
    esdp_next(&etm.r);
    CHECK(etm.r.p == NULL);

    evse = esdp_msg_evse_characteristics(&m);
    CHECK(view_eq(esdp_evse_characteristics_evse_id(&evse), "DE*PNX*E1234*1"));
    CHECK(!esdp_evse_characteristics_has_model(&evse));
    CHECK(esdp_evse_characteristics_model(&evse).ptr == NULL);
    CHECK(view_eq(esdp_evse_characteristics_firmware_version(&evse), "25.10"));
    CHECK(esdp_evse_characteristics_evse_id(&evse).ptr > in && esdp_evse_characteristics_evse_id(&evse).ptr < in + n);

    // extension not received: refs are empty all the way down, no crash
    {
        esdp_emsp_info_extension_ref_t e = esdp_msg_emsp_info(&m);
        esdp_emsp_identifiers_tuple_ref_t et = esdp_emsp_info_emsp_identifiers_tuples_list(&e);
        CHECK(e.r.p == NULL && et.r.p == NULL);
        l = esdp_emsp_identifiers_tuple_emsp_identifiers_list(&et);
        CHECK(l.p == NULL && oer_ref_view(&l).ptr == NULL);
    }
}

static void test_esdp_req_lists(void) {
    size_t n = load_vector(vec_dir, "esdp_req_evcc", in, sizeof(in));
    ext202_msg_t m;
    esdp_emsp_info_extension_ref_t e;
    esdp_emsp_identifiers_tuple_ref_t et;
    esdp_tls12_info_extension_ref_t tls;
    esdp_ev_characteristics_extension_ref_t ev;
    oer_ref_t l;
    oer_view_t v;

    CHECK(esdp_scan(in, n, &m) == OER_OK);
    e = esdp_msg_emsp_info(&m);
    et = esdp_emsp_info_emsp_identifiers_tuples_list(&e);
    l = esdp_emsp_identifiers_tuple_emsp_identifiers_list(&et);
    CHECK(l.left == 2 && view_eq(oer_ref_view(&l), "DE-PNX"));
    esdp_next(&l);
    CHECK(view_eq(oer_ref_view(&l), "DE-ABC"));
    tls = esdp_msg_tls12_info(&m);
    l = esdp_tls12_info_ca_root_key_identifiers_list(&tls);
    v = oer_ref_view(&l);
    CHECK(l.left == 2 && v.len == 20 && v.ptr[0] == 0x11);
    ev = esdp_msg_ev_characteristics(&m);
    CHECK(view_eq(esdp_ev_characteristics_world_manufacturer_identifier(&ev), "WVW"));
    CHECK(!esdp_ev_characteristics_has_vehicle_descriptor_section(&ev));
    CHECK(view_eq(esdp_ev_characteristics_evcc_software_version(&ev), "1.2.3"));
    CHECK(esdp_conductive_charging_interface_limitations_maximum_contactor_celsius_temperature(
              &(esdp_conductive_charging_interface_limitations_extension_ref_t){
                  esdp_msg_conductive_charging_interface_limitations(&m).r}) == 90);
}

static void test_enp_accessors(void) {
    size_t n = load_vector(vec_dir, "enp_ev_stop_reason", in, sizeof(in));
    ext202_msg_t m;
    enp_evse_grid_information_extension_ref_t g;
    enp_grid_code_impact_level_extension_ref_t gc;

    CHECK(enp_scan(in, n, &m) == OER_OK);
    CHECK(m.present == ENP_EXT_EV_STOP_REASON);
    CHECK(enp_msg_ev_stop_reason(&m) == ENP_EV_STOP_REASON_REACHED_TARGET_SOC);

    n = load_vector(vec_dir, "enp_grid", in, sizeof(in));
    CHECK(enp_scan(in, n, &m) == OER_OK);
    g = enp_msg_evse_grid_information(&m);
    CHECK(enp_evse_grid_information_grid_connection_point_status(&g) == ENP_GRID_CONNECTION_POINT_STATUS_DISCONNECTED);
    CHECK(enp_evse_grid_information_local_grid_operation_mode(&g) == ENP_LOCAL_GRID_OPERATION_MODE_ABNORMAL);
    gc = enp_msg_grid_code_impact_level(&m);
    CHECK(enp_grid_code_impact_level_grid_code_impact_level(&gc) == ENP_GRID_CODE_IMPACT_LEVEL_LEVEL2);
    CHECK(enp_grid_code_impact_level_has_grid_code_impact_level2_reason(&gc));
    CHECK(enp_grid_code_impact_level_grid_code_impact_level2_reason(&gc) ==
          ENP_GRID_CODE_IMPACT_LEVEL2_REASON_L2_UNINTENTIONAL_ISLAND_PROTECTION);
}


static void test_special_cases(void) {
    ext202_msg_t m;
    esdp_charging_interface_extension_ref_t ci;
    // 9 charging systems: oversized for extract (bound 8), read completely in place
    static const uint8_t many[] = {OVERSIZED_ECS_MSG};
    static const uint8_t dup[] = {0x00, 0x01, 0x02, 0x00, CI_ID, 0x03, 0x00, 0x0D, 0x01,
                                  0x00, CI_ID, 0x03, 0x00, 0x00, 0x00};
    static const uint8_t additions[] = {0x80, 0x01, 0x01, 0x80, CI_ID, 0x08, 0x80, 0x0D, 0x01, 0x02, 0x07, 0x80, 0x01,
                                        0x05, 0x02, 0x07, 0x80, 0x02, 0xAA, 0xBB, 0x03, 0x06, 0xC0, 0x00, 0x00, 0x01, 0x77};
    static const uint8_t long_enum[] = {0x00, 0x01, 0x01, 0x00, CI_ID, 0x05, 0x00, 0x82, 0x01, 0x2C, 0x01};
    oer_ref_t l;
    unsigned cnt = 0;

    CHECK(esdp_scan(many, sizeof(many), &m) == OER_OK);
    CHECK(m.present == (ESDP_EXT_ELECTRICAL_CHARGING_SYSTEM | ESDP_EXT_CHARGING_INTERFACE));
    CHECK(m.oversized == ESDP_EXT_ELECTRICAL_CHARGING_SYSTEM);
    {
        esdp_electrical_charging_system_extension_ref_t e = esdp_msg_electrical_charging_system(&m);
        for (l = esdp_electrical_charging_system_electrical_charging_systems_list(&e); l.p != NULL; esdp_next(&l)) {
            cnt++;
        }
        CHECK(cnt == 9 && !esdp_electrical_charging_system_has_control_pilot_bcb_toggle_support(&e));
    }

    CHECK(esdp_scan(dup, sizeof(dup), &m) == OER_OK);
    ci = esdp_msg_charging_interface(&m);
    CHECK(esdp_charging_interface_charging_interface(&ci) == ESDP_CHARGING_INTERFACE_IEC_62196_3_FF);

    CHECK(esdp_scan(additions, sizeof(additions), &m) == OER_OK);
    ci = esdp_msg_charging_interface(&m);
    CHECK(esdp_charging_interface_interface_type(&ci) == ESDP_INTERFACE_TYPE_CONNECTOR_PLUG);

    CHECK(esdp_scan(long_enum, sizeof(long_enum), &m) == OER_OK);
    ci = esdp_msg_charging_interface(&m);
    CHECK(esdp_charging_interface_charging_interface(&ci) == OER_ENUM_UNKNOWN);
    CHECK(esdp_charging_interface_interface_type(&ci) == ESDP_INTERFACE_TYPE_CONNECTOR_PLUG);
}

// A list that may be empty (SIZE (0..)), which none of the 202 schemas has: the runtime alone, on
// hand-written tables for S ::= SEQUENCE { list SEQUENCE (SIZE (0..4)) OF INTEGER (0..255) }.
static void test_empty_list(void) {
    static const oer_field_t fields[] = {
        {OER_K_SEQOF, 0u, 0u, 1u}, // 0 S.list
        {OER_K_U8, 0u, 0u, 0u},    // 1 S.list element
    };
    static const oer_type_t types[] = {
        {OER_K_SEQ, 0u, 1u, 0u, 0u, 0u},   // 0 S
        {OER_K_SEQOF, 0u, 4u, 1u, 0u, 1u}, // 1 S.list
    };
    static const oer_field_t s_field = {OER_K_SEQ, 0u, 0u, 0u};
    static const uint8_t empty[] = {0x01, 0x00};     // quantity 0
    static const uint8_t two[] = {0x01, 0x02, 7, 9}; // quantity 2: 7, 9
    const oer_module_t m = {fields, types};
    oer_ref_t s = {empty, &s_field, 0};
    oer_ref_t r = oer_ref_field(&m, &s, 0);

    CHECK(r.p == NULL && r.left == 0); // no element to read
    s.p = two;
    r = oer_ref_field(&m, &s, 0);
    CHECK(r.p != NULL && r.left == 2 && oer_ref_uint(&r) == 7);
    oer_ref_next(&m, &r);
    CHECK(r.p != NULL && r.left == 1 && oer_ref_uint(&r) == 9);
    oer_ref_next(&m, &r);
    CHECK(r.p == NULL);
}

int main(int argc, char** argv) {
    vec_dir = (argc > 1) ? argv[1] : "tests/vectors";
    test_esdp_res_accessors();
    test_esdp_req_lists();
    test_enp_accessors();
    test_special_cases();
    test_empty_list();
    return check_summary("test_inplace");
}
