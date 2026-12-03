// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// The cursor of the OER runtime (oer.c): the building blocks for message layers such as ext202.c and
// for the generated code of modules without a profile. Not needed by applications, which use the
// generated API (and oer.h for its types).
#pragma once

#include "oer.h"

#include <string.h> // memset in the init functions

#ifdef __cplusplus
extern "C" {
#endif

//
// Cursor
//

// A layer reads `in`, `pos` and `err`, and may set `pos` to resume writing into a buffer that already
// holds `pos` octets; everything else goes through the oer_read_* / oer_write_* functions.
// Errors are sticky: the first one wins, and every later call does nothing.

typedef struct {
    const uint8_t* in;      // decode input
    uint8_t* out;           // encode output
    size_t len;             // decode: end of input; encode: capacity
    size_t pos;             // next octet
    const oer_module_t* m;  // tables for the values
    uint8_t err;            // oer_result_t
    uint8_t over_bound;     // validation found a list longer than its local bound
} oer_ctx_t;

static inline void oer_fail(oer_ctx_t* c, oer_result_t e) {
    if (c->err == OER_OK) {
        c->err = (uint8_t)e;
    }
}

#if OER_ENABLE_DECODE
static inline void oer_read_init(oer_ctx_t* c, const oer_module_t* m, const uint8_t* buf, size_t len) {
    memset(c, 0, sizeof(*c));
    c->in = buf;
    c->len = len;
    c->m = m;
}
const uint8_t* oer_read(oer_ctx_t* c, size_t n); // n octets; NULL if they are not there
size_t oer_read_len(oer_ctx_t* c);               // length determinant (X.696 8.6)
uint32_t oer_read_quantity(oer_ctx_t* c);        // quantity field of a SEQUENCE OF (X.696 20)
bool oer_read_ext_bit(oer_ctx_t* c);             // preamble holding only the extension bit
void oer_read_additions(oer_ctx_t* c);           // skip extension additions (X.696 16.4-16.5)
// The value f, which takes exactly n octets (the contents of an open type): stored at base, or only
// validated if base is NULL. The cursor ends n octets further in any case. OER_ERR_BOUND (a list is
// longer than its local bound) is returned but not kept as `err`: validating, the value is complete
// and valid but can't be stored; storing, it was stored only partly.
oer_result_t oer_read_value_exact(oer_ctx_t* c, const oer_field_t* f, uint8_t* base, size_t n);
#endif

#if OER_ENABLE_ENCODE
static inline void oer_write_init(oer_ctx_t* c, const oer_module_t* m, uint8_t* buf, size_t cap) {
    memset(c, 0, sizeof(*c));
    c->out = buf;
    c->len = cap;
    c->m = m;
}
void oer_write_uint(oer_ctx_t* c, uint32_t v, size_t n); // big-endian, n octets
void oer_write_bytes(oer_ctx_t* c, const uint8_t* src, size_t n);
void oer_write_open(oer_ctx_t* c, const oer_field_t* f, const uint8_t* base); // open type: length + value
void oer_write_value(oer_ctx_t* c, const oer_field_t* f, const uint8_t* base); // the value f alone, no length
#endif

#ifdef __cplusplus
}
#endif
