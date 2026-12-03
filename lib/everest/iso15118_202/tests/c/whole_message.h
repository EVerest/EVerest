// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// Test helpers: a whole message in one <prefix>_extensions_t, for round trips and comparisons.
// The library itself encodes and extracts one extension at a time.
#pragma once

#include <string.h>

#include "enp_oer.h"
#include "esdp_oer.h"

// Scans buf and extracts every extension that fits into *out (zeroed first); out->present gets
// those bits, *oversized the extensions whose lists don't fit. Returns the scan result.
static inline oer_result_t extract_all_esdp(const uint8_t* buf, size_t len, esdp_extensions_t* out,
                                            uint16_t* oversized) {
    esdp_msg_t m;
    oer_result_t rc = esdp_scan(buf, len, &m);
    memset(out, 0, sizeof(*out));
    *oversized = m.oversized;
    if (rc != OER_OK) {
        return rc;
    }
#define EXTRACT(slot, bit)                                                                                             \
    if (esdp_extract_##slot(&m, &out->slot) == OER_OK) {                                                               \
        out->present = (uint16_t)(out->present | (bit));                                                               \
    }
    EXTRACT(charging_interface, ESDP_EXT_CHARGING_INTERFACE)
    EXTRACT(electrical_charging_system, ESDP_EXT_ELECTRICAL_CHARGING_SYSTEM)
    EXTRACT(ipv6_socket, ESDP_EXT_IPV6_SOCKET)
    EXTRACT(tls12_info, ESDP_EXT_TLS12_INFO)
    EXTRACT(charging_service, ESDP_EXT_CHARGING_SERVICE)
    EXTRACT(emsp_info, ESDP_EXT_EMSP_INFO)
    EXTRACT(ac_charging_parameters, ESDP_EXT_AC_CHARGING_PARAMETERS)
    EXTRACT(conductive_charging_interface_limitations, ESDP_EXT_CONDUCTIVE_CHARGING_INTERFACE_LIMITATIONS)
    EXTRACT(ev_characteristics, ESDP_EXT_EV_CHARACTERISTICS)
    EXTRACT(evse_characteristics, ESDP_EXT_EVSE_CHARACTERISTICS)
#undef EXTRACT
    return rc;
}

static inline oer_result_t extract_all_enp(const uint8_t* buf, size_t len, enp_extensions_t* out,
                                           uint16_t* oversized) {
    enp_msg_t m;
    oer_result_t rc = enp_scan(buf, len, &m);
    memset(out, 0, sizeof(*out));
    *oversized = m.oversized;
    if (rc != OER_OK) {
        return rc;
    }
#define EXTRACT(slot, bit)                                                                                             \
    if (enp_extract_##slot(&m, &out->slot) == OER_OK) {                                                                \
        out->present = (uint16_t)(out->present | (bit));                                                               \
    }
    EXTRACT(evse_grid_information, ENP_EXT_EVSE_GRID_INFORMATION)
    EXTRACT(grid_code_impact_level, ENP_EXT_GRID_CODE_IMPACT_LEVEL)
    EXTRACT(ev_stop_reason, ENP_EXT_EV_STOP_REASON)
    EXTRACT(evse_stop_reason, ENP_EXT_EVSE_STOP_REASON)
    EXTRACT(ev_derating_reason, ENP_EXT_EV_DERATING_REASON)
    EXTRACT(evse_derating_reason, ENP_EXT_EVSE_DERATING_REASON)
#undef EXTRACT
    return rc;
}

// begin, every extension in in->present, end
static inline oer_result_t encode_all_esdp(const esdp_extensions_t* in, uint8_t* buf, size_t cap, size_t* out_len) {
    esdp_encoder_t e;
    (void)esdp_encode_begin(&e, buf, cap);
    (void)esdp_encode_present(&e, in);
    return esdp_encode_end(&e, out_len);
}

static inline oer_result_t encode_all_enp(const enp_extensions_t* in, uint8_t* buf, size_t cap, size_t* out_len) {
    enp_encoder_t e;
    (void)enp_encode_begin(&e, buf, cap);
    (void)enp_encode_present(&e, in);
    return enp_encode_end(&e, out_len);
}

// by ExtensionSet, for code that handles both modules: out / in is an esdp_extensions_t or an
// enp_extensions_t (or a union holding them)
static inline oer_result_t extract_all(const ext202_set_t* s, const uint8_t* buf, size_t len, void* out,
                                       uint16_t* oversized) {
    return s == &esdp_extension_set ? extract_all_esdp(buf, len, (esdp_extensions_t*)out, oversized)
                                    : extract_all_enp(buf, len, (enp_extensions_t*)out, oversized);
}

static inline oer_result_t encode_all(const ext202_set_t* s, const void* in, uint8_t* buf, size_t cap,
                                      size_t* out_len) {
    return s == &esdp_extension_set ? encode_all_esdp((const esdp_extensions_t*)in, buf, cap, out_len)
                                    : encode_all_enp((const enp_extensions_t*)in, buf, cap, out_len);
}
