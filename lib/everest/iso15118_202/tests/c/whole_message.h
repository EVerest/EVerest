// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// Test helpers: a whole message in one <prefix>_extensions_t, for round trips and comparisons.
//
// rebuild_all scans a message and reads every received extension in place, rebuilding it as the
// structs the encoder takes; list elements go to a pool. It walks the descriptor tables, so it
// covers every type of both modules. The library itself never copies a received message.
#pragma once

#include <string.h>

#include "enp_oer.h"
#include "esdp_oer.h"

// where rebuilt list elements go
typedef struct {
    uint8_t* buf;
    size_t cap;
    size_t used;
    int full; // an element did not fit
} pool_t;

static inline void* pool_take(pool_t* p, size_t n) {
    size_t at = (p->used + 7u) & ~(size_t)7u; // aligned for any element struct
    if (n > p->cap || at > p->cap - n) {
        p->full = 1;
        return NULL;
    }
    p->used = at + n;
    return p->buf + at;
}

static void rebuild_value(const oer_module_t* m, const oer_ref_t* r, uint8_t* dst, pool_t* pool);

// the SEQUENCE at r into the struct at dst
static inline void rebuild_seq(const oer_module_t* m, const oer_ref_t* r, uint8_t* dst, pool_t* pool) {
    const oer_type_t* t = &m->types[r->f->arg];
    uint8_t k;
    for (k = 0; k < t->n; k++) {
        const oer_field_t* f = &m->fields[t->first + k];
        oer_ref_t sub = oer_ref_field(m, r, k);
        if (f->opt != 0u) {
            dst[f->opt - 1u] = sub.p != NULL;
            if (sub.p == NULL) {
                continue;
            }
        }
        if (f->kind == OER_K_SEQOF) {
            // the list struct {items, count}; sub is its first element
            const oer_type_t* lt = &m->types[f->arg];
            uint8_t* items = (uint8_t*)pool_take(pool, (size_t)sub.left * lt->elem_size);
            uint16_t count = 0;
            const uint8_t* stored = items;
            if (items == NULL) {
                return;
            }
            for (; sub.p != NULL; oer_ref_next(m, &sub)) {
                rebuild_value(m, &sub, items + (size_t)count++ * lt->elem_size, pool);
            }
            memcpy(dst + f->off, &stored, sizeof(stored));
            memcpy(dst + f->off + lt->count_off, &count, sizeof(count));
        } else {
            rebuild_value(m, &sub, dst + f->off, pool);
        }
    }
}

// the value at r (a component or a list element) at dst
static void rebuild_value(const oer_module_t* m, const oer_ref_t* r, uint8_t* dst, pool_t* pool) {
    switch (r->f->kind) {
    case OER_K_SEQ:
        rebuild_seq(m, r, dst, pool);
        break;
    case OER_K_ENUM:
    case OER_K_U8:
        *dst = (uint8_t)oer_ref_uint(r);
        break;
    case OER_K_U16: {
        uint16_t v = (uint16_t)oer_ref_uint(r);
        memcpy(dst, &v, sizeof(v));
        break;
    }
    case OER_K_FIXED:
        memcpy(dst, &r->p, sizeof(r->p));
        break;
    default: { // OER_K_VIEW
        oer_view_t v = oer_ref_view(r);
        memcpy(dst, &v, sizeof(v));
        break;
    }
    }
}

// the extension with this bit (<PREFIX>_EXT_...) of a scanned message into dst, its own struct;
// sets the bit in *present
static inline void rebuild_ext(const ext202_set_t* s, const ext202_msg_t* m, unsigned bit, void* dst,
                               uint16_t* present, pool_t* pool) {
    uint8_t i = 0;
    oer_ref_t r;
    while ((1u << i) != bit) {
        i++;
    }
    r = ext202_ref(s, m, i);
    if (r.p != NULL) {
        rebuild_value(&s->module, &r, (uint8_t*)dst, pool);
        *present = (uint16_t)(*present | bit);
    }
}

// Scans buf and rebuilds every received extension into *out (zeroed first). Returns the scan
// result, or OER_ERR_SPACE if the pool was too small.
static inline oer_result_t rebuild_all_esdp(const uint8_t* buf, size_t len, esdp_extensions_t* out, pool_t* pool) {
    esdp_msg_t m;
    oer_result_t rc = esdp_scan(buf, len, &m);
    memset(out, 0, sizeof(*out));
    pool->used = 0;
    pool->full = 0;
    if (rc != OER_OK) {
        return rc;
    }
#define REBUILD(slot, bit) rebuild_ext(&esdp_extension_set, &m, bit, &out->slot, &out->present, pool)
    REBUILD(charging_interface, ESDP_EXT_CHARGING_INTERFACE);
    REBUILD(electrical_charging_system, ESDP_EXT_ELECTRICAL_CHARGING_SYSTEM);
    REBUILD(ipv6_socket, ESDP_EXT_IPV6_SOCKET);
    REBUILD(tls12_info, ESDP_EXT_TLS12_INFO);
    REBUILD(charging_service, ESDP_EXT_CHARGING_SERVICE);
    REBUILD(emsp_info, ESDP_EXT_EMSP_INFO);
    REBUILD(ac_charging_parameters, ESDP_EXT_AC_CHARGING_PARAMETERS);
    REBUILD(conductive_charging_interface_limitations, ESDP_EXT_CONDUCTIVE_CHARGING_INTERFACE_LIMITATIONS);
    REBUILD(ev_characteristics, ESDP_EXT_EV_CHARACTERISTICS);
    REBUILD(evse_characteristics, ESDP_EXT_EVSE_CHARACTERISTICS);
#undef REBUILD
    return pool->full ? OER_ERR_SPACE : OER_OK;
}

static inline oer_result_t rebuild_all_enp(const uint8_t* buf, size_t len, enp_extensions_t* out, pool_t* pool) {
    enp_msg_t m;
    oer_result_t rc = enp_scan(buf, len, &m);
    memset(out, 0, sizeof(*out));
    pool->used = 0;
    pool->full = 0;
    if (rc != OER_OK) {
        return rc;
    }
#define REBUILD(slot, bit) rebuild_ext(&enp_extension_set, &m, bit, &out->slot, &out->present, pool)
    REBUILD(evse_grid_information, ENP_EXT_EVSE_GRID_INFORMATION);
    REBUILD(grid_code_impact_level, ENP_EXT_GRID_CODE_IMPACT_LEVEL);
    REBUILD(ev_stop_reason, ENP_EXT_EV_STOP_REASON);
    REBUILD(evse_stop_reason, ENP_EXT_EVSE_STOP_REASON);
    REBUILD(ev_derating_reason, ENP_EXT_EV_DERATING_REASON);
    REBUILD(evse_derating_reason, ENP_EXT_EVSE_DERATING_REASON);
#undef REBUILD
    return pool->full ? OER_ERR_SPACE : OER_OK;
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
static inline oer_result_t rebuild_all(const ext202_set_t* s, const uint8_t* buf, size_t len, void* out,
                                       pool_t* pool) {
    return s == &esdp_extension_set ? rebuild_all_esdp(buf, len, (esdp_extensions_t*)out, pool)
                                    : rebuild_all_enp(buf, len, (enp_extensions_t*)out, pool);
}

static inline oer_result_t encode_all(const ext202_set_t* s, const void* in, uint8_t* buf, size_t cap,
                                      size_t* out_len) {
    return s == &esdp_extension_set ? encode_all_esdp((const esdp_extensions_t*)in, buf, cap, out_len)
                                    : encode_all_enp((const enp_extensions_t*)in, buf, cap, out_len);
}
