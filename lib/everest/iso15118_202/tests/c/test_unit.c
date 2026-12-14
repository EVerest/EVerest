// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// C unit tests: golden vectors (decode, field checks, encode from const tables) and
// negative/robustness cases. Decoded messages are rebuilt as structs from the in-place refs
// (whole_message.h); test_accessors.c reads them through the generated accessors.
// Usage: test_unit <tests/vectors dir>
#include <stdio.h>
#include <string.h>

#include "enp_oer.h"
#include "esdp_oer.h"
#include "test_common.h"
#include "vectors.h"
#include "whole_message.h"

static const char* vec_dir;
static uint8_t in[2048];
static uint8_t out[2048];

static union {
    esdp_extensions_t esdp;
    enp_extensions_t enp;
} u;

// list elements of rebuilt messages: pool_b for a second message alive at the same time
static uint8_t pool_a_buf[1 << 16];
static uint8_t pool_b_buf[1 << 16];
static pool_t pool_a = {pool_a_buf, sizeof(pool_a_buf), 0, 0};
static pool_t pool_b = {pool_b_buf, sizeof(pool_b_buf), 0, 0};

//
// Golden
//

static void test_golden_roundtrip(void) {
    size_t i;
    for (i = 0; i < N_VECTORS; i++) {
        size_t n = load_vector(vec_dir, vector_names[i], in, sizeof(in));
        size_t m = 0;
        CHECK(rebuild_all(vector_set(vector_names[i]), in, n, &u, &pool_a) == OER_OK);
        CHECK(encode_all(vector_set(vector_names[i]), &u, out, sizeof(out), &m) == OER_OK);
        CHECK(m == n && memcmp(in, out, n) == 0);
    }
}

static void test_golden_esdp_res_fields(void) {
    esdp_extensions_t e;
    size_t n = load_vector(vec_dir, "esdp_res_secc", in, sizeof(in));
    static const uint8_t addr[16] = {ADDR_FE80_1};
    const esdp_charging_service_tuple_t* t;

    CHECK(rebuild_all_esdp(in, n, &e, &pool_a) == OER_OK);
    CHECK(e.present == (ESDP_EXT_CHARGING_INTERFACE | ESDP_EXT_ELECTRICAL_CHARGING_SYSTEM | ESDP_EXT_IPV6_SOCKET |
                        ESDP_EXT_CHARGING_SERVICE | ESDP_EXT_EVSE_CHARACTERISTICS));
    CHECK(e.charging_interface.charging_interface == ESDP_CHARGING_INTERFACE_IEC_62196_3_FF);
    CHECK(e.charging_interface.interface_type == ESDP_INTERFACE_TYPE_CONNECTOR_PLUG);
    CHECK(e.electrical_charging_system.electrical_charging_systems_list.count == 1);
    CHECK(e.electrical_charging_system.electrical_charging_systems_list.items[0] ==
          ESDP_ELECTRICAL_CHARGING_SYSTEM_IEC61851_23_ED2);
    CHECK(e.electrical_charging_system.has_control_pilot_bcb_toggle_support);
    CHECK(e.electrical_charging_system.control_pilot_bcb_toggle_support.items[0] ==
          ESDP_CONTROL_PILOT_BCB_TOGGLE_SUPPORT_SLAC_VALIDATION);
    CHECK(e.ipv6_socket.ipv6_socket_tuples_list.count == 1);
    CHECK(memcmp(e.ipv6_socket.ipv6_socket_tuples_list.items[0].ipv6_address, addr, 16) == 0);
    CHECK(e.ipv6_socket.ipv6_socket_tuples_list.items[0].tcp_port == 15118);
    t = &e.charging_service.charging_service_tuples_list.items[0];
    CHECK(t->hlc_protocol == ESDP_HLC_PROTOCOL_ISO_15118_20_2022);
    CHECK(t->has_pricing_information && t->pricing_information.pricing_types_list.items[0] ==
                                            ESDP_PRICING_TYPE_ABSOLUTE_PRICING);
    CHECK(t->security_profile_tuple_list.items[0].authorization_method_list.count == 2);
    CHECK(t->security_profile_tuple_list.items[0].authorization_method_list.items[1] ==
          ESDP_AUTHORIZATION_METHOD_PNC_20);
    CHECK(t->security_profile_tuple_list.items[0].energy_transfer_mode_tuple_list.items[1].control_mode ==
          ESDP_CONTROL_MODE_EVSE_CONTROLLED);
    CHECK(view_eq(e.evse_characteristics.evse_id, "DE*PNX*E1234*1"));
    CHECK(!e.evse_characteristics.has_model && e.evse_characteristics.has_firmware_version);
    CHECK(view_eq(e.evse_characteristics.firmware_version, "25.10"));
    // zero-copy: views point into the input buffer
    CHECK(e.evse_characteristics.evse_id.ptr > in && e.evse_characteristics.evse_id.ptr < in + n);
}

// builds the esdp_res_secc vector from scratch, the way an SECC application would: the lists are
// const tables, only the extension structs are filled at run time
static const uint8_t secc_addr[16] = {ADDR_FE80_1};
static const esdp_electrical_charging_system_t secc_systems[] = {ESDP_ELECTRICAL_CHARGING_SYSTEM_IEC61851_23_ED2};
static const esdp_control_pilot_bcb_toggle_support_t secc_bcb[] = {
    ESDP_CONTROL_PILOT_BCB_TOGGLE_SUPPORT_SLAC_VALIDATION};
static const esdp_security_profile_t secc_profiles[] = {ESDP_SECURITY_PROFILE_ISO_15118_20_2022};
static const esdp_ipv6_socket_tuple_t secc_sockets[] = {
    {secc_addr, 15118, {secc_profiles, 1}},
};
static const esdp_pricing_type_t secc_pricing[] = {ESDP_PRICING_TYPE_ABSOLUTE_PRICING};
static const esdp_authorization_method_t secc_auth[] = {ESDP_AUTHORIZATION_METHOD_EIM,
                                                        ESDP_AUTHORIZATION_METHOD_PNC_20};
static const esdp_energy_transfer_mode_tuple_t secc_modes[] = {
    {ESDP_ENERGY_TRANSFER_MODE_DC, ESDP_CONTROL_MODE_EV_SPONTANEOUS},
    {ESDP_ENERGY_TRANSFER_MODE_DC_BPT, ESDP_CONTROL_MODE_EVSE_CONTROLLED},
};
static const esdp_security_profile_tuple_t secc_profile_tuples[] = {
    {ESDP_SECURITY_PROFILE_ISO_15118_20_2022, {secc_auth, 2}, {secc_modes, 2}},
};
static const esdp_charging_service_tuple_t secc_services[] = {
    {true, ESDP_HLC_PROTOCOL_ISO_15118_20_2022, {{secc_pricing, 1}}, {secc_profile_tuples, 1}},
};

static void test_golden_esdp_res_encode(void) {
    esdp_extensions_t e;
    size_t n = load_vector(vec_dir, "esdp_res_secc", in, sizeof(in));
    size_t m = 0;

    memset(&e, 0, sizeof(e));
    e.present = ESDP_EXT_CHARGING_INTERFACE | ESDP_EXT_ELECTRICAL_CHARGING_SYSTEM | ESDP_EXT_IPV6_SOCKET |
                ESDP_EXT_CHARGING_SERVICE | ESDP_EXT_EVSE_CHARACTERISTICS;

    e.charging_interface.charging_interface = ESDP_CHARGING_INTERFACE_IEC_62196_3_FF;
    e.charging_interface.interface_type = ESDP_INTERFACE_TYPE_CONNECTOR_PLUG;

    e.electrical_charging_system.electrical_charging_systems_list.items = secc_systems;
    e.electrical_charging_system.electrical_charging_systems_list.count = 1;
    e.electrical_charging_system.has_control_pilot_bcb_toggle_support = true;
    e.electrical_charging_system.control_pilot_bcb_toggle_support.items = secc_bcb;
    e.electrical_charging_system.control_pilot_bcb_toggle_support.count = 1;

    e.ipv6_socket.ipv6_socket_tuples_list.items = secc_sockets;
    e.ipv6_socket.ipv6_socket_tuples_list.count = 1;

    e.charging_service.charging_service_tuples_list.items = secc_services;
    e.charging_service.charging_service_tuples_list.count = 1;

    e.evse_characteristics.evse_id = str_view("DE*PNX*E1234*1");
    e.evse_characteristics.has_firmware_version = true;
    e.evse_characteristics.firmware_version = str_view("25.10");

    CHECK(encode_all_esdp(&e, out, sizeof(out), &m) == OER_OK);
    CHECK(m == n && memcmp(out, in, n) == 0);
}

static void test_golden_enp(void) {
    enp_extensions_t e;
    size_t n = load_vector(vec_dir, "enp_ev_stop_reason", in, sizeof(in));
    size_t m = 0;

    memset(&e, 0, sizeof(e));
    e.present = ENP_EXT_EV_STOP_REASON;
    e.ev_stop_reason = ENP_EV_STOP_REASON_REACHED_TARGET_SOC;
    CHECK(encode_all_enp(&e, out, sizeof(out), &m) == OER_OK);
    CHECK(m == n && memcmp(out, in, n) == 0);

    n = load_vector(vec_dir, "enp_grid", in, sizeof(in));
    CHECK(rebuild_all_enp(in, n, &e, &pool_a) == OER_OK);
    CHECK(e.present == (ENP_EXT_EVSE_GRID_INFORMATION | ENP_EXT_GRID_CODE_IMPACT_LEVEL));
    CHECK(e.evse_grid_information.grid_connection_point_status == ENP_GRID_CONNECTION_POINT_STATUS_DISCONNECTED);
    CHECK(e.evse_grid_information.local_grid_operation_mode == ENP_LOCAL_GRID_OPERATION_MODE_ABNORMAL);
    CHECK(e.grid_code_impact_level.grid_code_impact_level == ENP_GRID_CODE_IMPACT_LEVEL_LEVEL2);
    CHECK(e.grid_code_impact_level.has_grid_code_impact_level2_reason);
    CHECK(e.grid_code_impact_level.grid_code_impact_level2_reason ==
          ENP_GRID_CODE_IMPACT_LEVEL2_REASON_L2_UNINTENTIONAL_ISLAND_PROTECTION);
}

//
// Sending one extension at a time
//

static void test_piecewise_encode(void) {
    static uint8_t again[2048];
    esdp_extensions_t e;
    esdp_extensions_t e2;
    esdp_encoder_t enc;
    enp_encoder_t penc;
    enp_ev_stop_reason_t reason = ENP_EV_STOP_REASON_REACHED_TARGET_SOC;
    size_t n = load_vector(vec_dir, "esdp_res_secc", in, sizeof(in));
    size_t m = 0;
    size_t k = 0;

    CHECK(rebuild_all_esdp(in, n, &e, &pool_a) == OER_OK);

    // in set order: the octets of the vector
    CHECK(esdp_encode_begin(&enc, out, sizeof(out)) == OER_OK);
    CHECK(esdp_encode_charging_interface(&enc, &e.charging_interface) == OER_OK);
    CHECK(esdp_encode_electrical_charging_system(&enc, &e.electrical_charging_system) == OER_OK);
    CHECK(esdp_encode_ipv6_socket(&enc, &e.ipv6_socket) == OER_OK);
    CHECK(esdp_encode_charging_service(&enc, &e.charging_service) == OER_OK);
    CHECK(esdp_encode_evse_characteristics(&enc, &e.evse_characteristics) == OER_OK);
    CHECK(esdp_encode_end(&enc, &m) == OER_OK && m == n && memcmp(out, in, n) == 0);

    // another order: other octets, the same list content
    (void)esdp_encode_begin(&enc, out, sizeof(out));
    (void)esdp_encode_evse_characteristics(&enc, &e.evse_characteristics);
    (void)esdp_encode_charging_service(&enc, &e.charging_service);
    (void)esdp_encode_ipv6_socket(&enc, &e.ipv6_socket);
    (void)esdp_encode_electrical_charging_system(&enc, &e.electrical_charging_system);
    (void)esdp_encode_charging_interface(&enc, &e.charging_interface);
    CHECK(esdp_encode_end(&enc, &m) == OER_OK && m == n && memcmp(out, in, n) != 0);
    CHECK(rebuild_all_esdp(out, m, &e2, &pool_b) == OER_OK && e2.present == e.present);
    CHECK(encode_all_esdp(&e2, again, sizeof(again), &k) == OER_OK && k == n && memcmp(again, in, n) == 0);

    // errors are sticky: an extension added twice spoils the list
    (void)esdp_encode_begin(&enc, out, sizeof(out));
    CHECK(esdp_encode_charging_interface(&enc, &e.charging_interface) == OER_OK);
    CHECK(esdp_encode_charging_interface(&enc, &e.charging_interface) == OER_ERR_VALUE);
    CHECK(esdp_encode_ipv6_socket(&enc, &e.ipv6_socket) == OER_ERR_VALUE);
    m = 1;
    CHECK(esdp_encode_end(&enc, &m) == OER_ERR_VALUE && m == 0);

    // nothing added: SIZE (1..MAX)
    (void)esdp_encode_begin(&enc, out, sizeof(out));
    CHECK(esdp_encode_end(&enc, &m) == OER_ERR_VALUE && m == 0);

    // too small for the list head, or for the first extension
    CHECK(esdp_encode_begin(&enc, out, 2) == OER_ERR_SPACE);
    CHECK(esdp_encode_charging_interface(&enc, &e.charging_interface) == OER_ERR_SPACE);
    CHECK(esdp_encode_end(&enc, &m) == OER_ERR_SPACE && m == 0);
    CHECK(esdp_encode_begin(&enc, out, 20) == OER_OK);
    CHECK(esdp_encode_charging_interface(&enc, &e.charging_interface) == OER_ERR_SPACE);
    CHECK(esdp_encode_end(&enc, &m) == OER_ERR_SPACE && m == 0);

    // an extension that is a bare ENUMERATED (ENP)
    n = load_vector(vec_dir, "enp_ev_stop_reason", in, sizeof(in));
    CHECK(enp_encode_begin(&penc, out, sizeof(out)) == OER_OK);
    CHECK(enp_encode_ev_stop_reason(&penc, &reason) == OER_OK);
    CHECK(enp_encode_end(&penc, &m) == OER_OK && m == n && memcmp(out, in, n) == 0);
}

//
// Negative
//

static void test_truncation(void) {
    size_t i;
    size_t k;
    for (i = 0; i < N_VECTORS; i++) {
        size_t n = load_vector(vec_dir, vector_names[i], in, sizeof(in));
        for (k = 0; k < n; k++) {
            oer_result_t rc = rebuild_all(vector_set(vector_names[i]), in, k, &u, &pool_a);
            CHECK(rc == OER_ERR_TRUNCATED || rc == OER_ERR_INVALID);
            CHECK(u.esdp.present == 0);
        }
        in[n] = 0x00; // trailing octet
        CHECK(rebuild_all(vector_set(vector_names[i]), in, n + 1, &u, &pool_a) == OER_ERR_INVALID);
    }
}


static oer_result_t dec(const uint8_t* buf, size_t n, esdp_extensions_t* e) {
    return rebuild_all_esdp(buf, n, e, &pool_a);
}

static void test_unknown_and_duplicate(void) {
    esdp_extensions_t e;
    static const uint8_t unknown_only[] = {0x00, 0x01, 0x01, 0x00, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11,
                                           0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x02, 0xAB, 0xCD};
    static const uint8_t dup[] = {0x00, 0x01, 0x02,                         // 2 extensions
                                  0x00, CI_ID, 0x03, 0x00, 0x0D, 0x01,      // ff, connector-plug
                                  0x00, CI_ID, 0x03, 0x00, 0x00, 0x00};     // type-1, socket-inlet: ignored
    CHECK(dec(unknown_only, sizeof(unknown_only), &e) == OER_OK && e.present == 0);
    CHECK(dec(dup, sizeof(dup), &e) == OER_OK);
    CHECK(e.present == ESDP_EXT_CHARGING_INTERFACE);
    CHECK(e.charging_interface.charging_interface == ESDP_CHARGING_INTERFACE_IEC_62196_3_FF);
}

static void test_extension_additions_skipped(void) {
    esdp_extensions_t e;
    size_t m = 0;
    // extension bit set at all three levels, each followed by one addition
    static const uint8_t msg[] = {
        0x80, 0x01, 0x01,                   // ESDPExtensions: ext bit, 1 element
        0x80, CI_ID,                        // ESDPExtension: ext bit
        0x08,                               // open type length 8
        0x80, 0x0D, 0x01,                   //   ChargingInterfaceExtension: ext bit, ff, connector-plug
        0x02, 0x07, 0x80,                   //   addition bitmap: 2 octets, 7 unused bits, bit 0 set
        0x01, 0x05,                         //   addition 1 as open type
        0x02, 0x07, 0x80, 0x02, 0xAA, 0xBB, // ESDPExtension additions
        0x03, 0x06, 0xC0, 0x00, 0x00, 0x01, 0x77 // ESDPExtensions additions: 2 bits set, 2 open types
    };
    static const uint8_t canonical[] = {0x00, 0x01, 0x01, 0x00, CI_ID, 0x03, 0x00, 0x0D, 0x01};
    CHECK(dec(msg, sizeof(msg), &e) == OER_OK);
    CHECK(e.present == ESDP_EXT_CHARGING_INTERFACE);
    CHECK(e.charging_interface.interface_type == ESDP_INTERFACE_TYPE_CONNECTOR_PLUG);
    CHECK(encode_all_esdp(&e, out, sizeof(out), &m) == OER_OK);
    CHECK(m == sizeof(canonical) && memcmp(out, canonical, m) == 0);
}

static void test_enum_values(void) {
    esdp_extensions_t e;
    size_t m = 0;
    uint8_t short_form[] = {0x00, 0x01, 0x01, 0x00, CI_ID, 0x03, 0x00, 0x63, 0x01};   // 99: unknown, short
    uint8_t long_form[] = {0x00, 0x01, 0x01, 0x00, CI_ID, 0x05, 0x00, 0x82, 0x01, 0x2C, 0x01}; // 300
    uint8_t long_empty[] = {0x00, 0x01, 0x01, 0x00, CI_ID, 0x03, 0x00, 0x80, 0x01};
    CHECK(dec(short_form, sizeof(short_form), &e) == OER_OK && e.charging_interface.charging_interface == 99);
    CHECK(dec(long_form, sizeof(long_form), &e) == OER_OK);
    CHECK(e.charging_interface.charging_interface == OER_ENUM_UNKNOWN);
    CHECK(encode_all_esdp(&e, out, sizeof(out), &m) == OER_ERR_VALUE); // cannot re-encode unknown
    CHECK(dec(long_empty, sizeof(long_empty), &e) == OER_ERR_INVALID);
}

static void test_malformed(void) {
    esdp_extensions_t e;
    uint8_t padding[] = {0x00, 0x01, 0x01, 0x00, CI_ID, 0x03, 0x01, 0x0D, 0x01};        // padding bit set
    uint8_t list_padding[] = {0x40, 0x01, 0x01, 0x00, CI_ID, 0x03, 0x00, 0x0D, 0x01};   // outer padding bit
    uint8_t empty_list[] = {0x00, 0x01, 0x00};                                          // SIZE (1..MAX)
    uint8_t empty_inner[] = {0x00, 0x01, 0x01, 0x00, ECS_ID, 0x03, 0x00, 0x01, 0x00};   // 0 charging systems
    uint8_t short_open[] = {0x00, 0x01, 0x01, 0x00, CI_ID, 0x04, 0x00, 0x0D, 0x01, 0x00}; // unused byte inside
    uint8_t len0_long[] = {0x00, 0x01, 0x01, 0x00, CI_ID, 0x80};                        // invalid length form
    uint8_t non_minimal_len[] = {0x00, 0x01, 0x01, 0x00, CI_ID, 0x81, 0x03, 0x00, 0x0D, 0x01}; // accepted
    uint8_t port0[] = {0x00, 0x01, 0x01, 0x00, 0xA2, 0x39, 0x8E, 0x1B, 0x3C, 0x79, 0x49, 0x5D, 0x9C, 0xE1, 0xBD,
                       0x10, 0x8D, 0xEC, 0x56, 0x4E, 0x19, 0x00, 0x01, 0x01, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                       0, 0, 0, 0, 0, 0, 0x00, 0x00, 0x01, 0x01, 0x00};                  // tcpPort 0
    CHECK(dec(padding, sizeof(padding), &e) == OER_ERR_INVALID);
    CHECK(dec(list_padding, sizeof(list_padding), &e) == OER_ERR_INVALID);
    CHECK(dec(empty_list, sizeof(empty_list), &e) == OER_ERR_INVALID);
    CHECK(dec(empty_inner, sizeof(empty_inner), &e) == OER_ERR_INVALID);
    CHECK(dec(short_open, sizeof(short_open), &e) == OER_ERR_INVALID);
    CHECK(dec(len0_long, sizeof(len0_long), &e) == OER_ERR_INVALID);
    CHECK(dec(non_minimal_len, sizeof(non_minimal_len), &e) == OER_OK && e.present == ESDP_EXT_CHARGING_INTERFACE);
    CHECK(dec(port0, sizeof(port0), &e) == OER_ERR_INVALID);
}

// a list of any length is read and re-encoded completely
static void test_long_list(void) {
    esdp_extensions_t e;
    size_t m = 0;
    uint8_t data[] = {NINE_ECS_MSG};
    static const uint8_t canonical_ci[] = {0x00, CI_ID, 0x03, 0x00, 0x0D, 0x01};
    CHECK(dec(data, sizeof(data), &e) == OER_OK);
    CHECK(e.present == (ESDP_EXT_ELECTRICAL_CHARGING_SYSTEM | ESDP_EXT_CHARGING_INTERFACE));
    CHECK(e.electrical_charging_system.electrical_charging_systems_list.count == 9);
    CHECK(e.electrical_charging_system.electrical_charging_systems_list.items[8] == 31);
    CHECK(e.charging_interface.charging_interface == ESDP_CHARGING_INTERFACE_IEC_62196_3_FF);
    CHECK(encode_all_esdp(&e, out, sizeof(out), &m) == OER_OK); // ExtensionSet order: CI first
    CHECK(m == sizeof(data) && memcmp(out + 3, canonical_ci, sizeof(canonical_ci)) == 0);
    CHECK(memcmp(out + 3 + sizeof(canonical_ci), data + 3, sizeof(data) - 3 - sizeof(canonical_ci)) == 0);
}

// absent extensions and failed scans: the accessors give NULL refs
static void test_absent(void) {
    esdp_msg_t msg;
    size_t n = load_vector(vec_dir, "esdp_res_secc", in, sizeof(in));

    CHECK(esdp_scan(in, n, &msg) == OER_OK);
    CHECK(esdp_msg_tls12_info(&msg).r.p == NULL); // not received
    CHECK(esdp_msg_evse_characteristics(&msg).r.p != NULL);

    CHECK(esdp_scan(in, n - 1, &msg) != OER_OK); // a failed scan leaves nothing to read
    CHECK(msg.present == 0 && esdp_msg_evse_characteristics(&msg).r.p == NULL);
}

static void test_encode_errors(void) {
    esdp_extensions_t e;
    esdp_ipv6_socket_tuple_t socket;
    size_t n;
    size_t cap;
    size_t m = 0;

    memset(&e, 0, sizeof(e));
    CHECK(encode_all_esdp(&e, out, sizeof(out), &m) == OER_ERR_VALUE); // nothing present

    e.present = ESDP_EXT_ELECTRICAL_CHARGING_SYSTEM;
    CHECK(encode_all_esdp(&e, out, sizeof(out), &m) == OER_ERR_VALUE); // count 0: SIZE (1..MAX)
    e.electrical_charging_system.electrical_charging_systems_list.count = 1;
    CHECK(encode_all_esdp(&e, out, sizeof(out), &m) == OER_ERR_VALUE); // items NULL

    e.present = ESDP_EXT_EVSE_CHARACTERISTICS;
    e.evse_characteristics.evse_id.len = 3; // NULL ptr with length
    CHECK(encode_all_esdp(&e, out, sizeof(out), &m) == OER_ERR_VALUE);
    e.evse_characteristics.evse_id = str_view(""); // SIZE (1..MAX)
    CHECK(encode_all_esdp(&e, out, sizeof(out), &m) == OER_ERR_VALUE);

    e.present = ESDP_EXT_IPV6_SOCKET; // ipv6Address NULL
    memset(&socket, 0, sizeof(socket));
    socket.tcp_port = 15118;
    socket.security_profile_list.items = secc_profiles;
    socket.security_profile_list.count = 1;
    e.ipv6_socket.ipv6_socket_tuples_list.items = &socket;
    e.ipv6_socket.ipv6_socket_tuples_list.count = 1;
    CHECK(encode_all_esdp(&e, out, sizeof(out), &m) == OER_ERR_VALUE);

    // every output capacity smaller than needed fails cleanly (ASan checks for overruns)
    n = load_vector(vec_dir, "esdp_long_open_type", in, sizeof(in));
    CHECK(dec(in, n, &e) == OER_OK);
    for (cap = 0; cap < n; cap++) {
        CHECK(encode_all_esdp(&e, out, cap, &m) == OER_ERR_SPACE && m == 0);
    }
    CHECK(encode_all_esdp(&e, out, n, &m) == OER_OK && m == n && memcmp(out, in, n) == 0);
}

int main(int argc, char** argv) {
    vec_dir = (argc > 1) ? argv[1] : "tests/vectors";
    test_golden_roundtrip();
    test_golden_esdp_res_fields();
    test_golden_esdp_res_encode();
    test_golden_enp();
    test_piecewise_encode();
    test_truncation();
    test_unknown_and_duplicate();
    test_extension_additions_skipped();
    test_enum_values();
    test_malformed();
    test_long_list();
    test_absent();
    test_encode_errors();
    return check_summary("test_unit");
}
