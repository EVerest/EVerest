// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// Table-driven Canonical-OER (ITU-T X.696) codec runtime, see oer.h. Generic: the ISO 15118-202
// extension lists are in ext202.c, which uses the cursor functions defined here (oer_cursor.h).
//
// Supported subset (all the ISO 15118-202 schemas need):
//  - SEQUENCE with OPTIONAL components and extension marker (additions are skipped on decode)
//  - SEQUENCE OF with size lower bound and a local upper bound
//  - ENUMERATED (values 0..127 encodable, unknown values accepted on decode)
//  - INTEGER (lb..255), INTEGER (lb..65535) with lb >= 0
//  - fixed-size OCTET STRING, variable-size OCTET STRING / UTF8String (zero-copy)
//  - open types (length + value)
#include "oer_cursor.h"

#include <string.h>

// number of preamble bits of a SEQUENCE: extension bit + one per OPTIONAL component
static unsigned preamble_bits(const oer_ctx_t* c, const oer_type_t* t) {
    const oer_field_t* f = &c->m->fields[t->first];
    unsigned bits = t->flags & OER_F_EXTENSIBLE;
    unsigned i;
    for (i = 0; i < t->n; i++) {
        bits += (f[i].opt != 0u) ? 1u : 0u;
    }
    return bits;
}

//
// Decoder
//
#if OER_ENABLE_DECODE

// The walker stores values only when it has a destination: dst == NULL means "validate only".
// Validation checks every element of a list; a list longer than its local bound is valid OER, so it
// only sets c->over_bound. When storing, such a list does not fit the struct: OER_ERR_BOUND.

const uint8_t* oer_read(oer_ctx_t* c, size_t n) {
    const uint8_t* p = c->in + c->pos;
    if (c->err != OER_OK || n > c->len - c->pos) {
        oer_fail(c, OER_ERR_TRUNCATED);
        return NULL;
    }
    c->pos += n;
    return p;
}

// big-endian unsigned, n <= 4
static uint32_t read_uint(oer_ctx_t* c, size_t n) {
    const uint8_t* p = oer_read(c, n);
    uint32_t v = 0;
    if (p != NULL) {
        while (n-- != 0u) {
            v = (v << 8) | *p++;
        }
    }
    return v;
}

// length determinant (X.696 8.6)
size_t oer_read_len(oer_ctx_t* c) {
    uint32_t n = read_uint(c, 1);
    if ((n & 0x80u) != 0u) {
        n &= 0x7Fu;
        if (n == 0u || n > 4u) {
            oer_fail(c, OER_ERR_INVALID);
            return 0;
        }
        n = read_uint(c, n);
    }
    return n;
}

// skip extension additions after the root components (X.696 16.4-16.5)
void oer_read_additions(oer_ctx_t* c) {
    size_t n = oer_read_len(c);
    const uint8_t* bitmap = oer_read(c, n);
    unsigned cnt = 0;
    size_t i;
    if (bitmap == NULL) {
        return;
    }
    if (n < 2u) {
        oer_fail(c, OER_ERR_INVALID);
        return;
    }
    for (i = 1; i < n; i++) { // bitmap[0] = number of unused bits
        uint8_t b = bitmap[i];
        for (; b != 0u; b &= (uint8_t)(b - 1u)) {
            cnt++;
        }
    }
    while (cnt-- != 0u && c->err == OER_OK) {
        (void)oer_read(c, oer_read_len(c)); // each addition is an open type
    }
}

// reads the preamble, returns it MSB-aligned with the padding verified to be zero
static uint32_t read_preamble(oer_ctx_t* c, unsigned bits) {
    size_t n = (bits + 7u) / 8u;
    uint32_t pre;
    if (n == 0u) {
        return 0;
    }
    pre = read_uint(c, n) << (32u - 8u * n);
    if (bits < 32u && (pre << bits) != 0u) {
        oer_fail(c, OER_ERR_INVALID);
    }
    return pre;
}

static void dec_field(oer_ctx_t* c, const oer_field_t* f, uint8_t* base);

static void dec_seq(oer_ctx_t* c, const oer_type_t* t, uint8_t* dst) {
    const oer_field_t* f = &c->m->fields[t->first];
    uint32_t pre = read_preamble(c, preamble_bits(c, t));
    bool ext = false;
    unsigned i;

    if ((t->flags & OER_F_EXTENSIBLE) != 0u) {
        ext = (pre & 0x80000000u) != 0u;
        pre <<= 1;
    }
    for (i = 0; i < t->n && c->err == OER_OK; i++, f++) {
        if (f->opt != 0u) {
            uint8_t present = (uint8_t)(pre >> 31);
            pre <<= 1;
            if (dst != NULL) {
                dst[f->opt - 1u] = present;
            }
            if (present == 0u) {
                continue;
            }
        }
        dec_field(c, f, dst);
    }
    if (ext) {
        oer_read_additions(c);
    }
}

static void dec_seqof(oer_ctx_t* c, const oer_type_t* t, uint8_t* dst) {
    uint32_t n = oer_read_quantity(c);
    uint32_t i;
    if (c->err != OER_OK) {
        return;
    }
    if (n < t->flags) {
        oer_fail(c, OER_ERR_INVALID);
        return;
    }
    if (n > t->n) {
        if (dst != NULL) {
            oer_fail(c, OER_ERR_BOUND); // does not fit items[]
            return;
        }
        c->over_bound = 1; // valid, but too long to be stored
    }
    if (dst != NULL) {
        *dst = (uint8_t)n;
    }
    for (i = 0; i < n && c->err == OER_OK; i++) {
        dec_field(c, &c->m->fields[t->first], dst != NULL ? dst + t->items_off + i * t->elem_size : NULL);
    }
}

static void dec_field(oer_ctx_t* c, const oer_field_t* f, uint8_t* base) {
    uint8_t* dst = base != NULL ? base + f->off : NULL;
    const uint8_t* p;
    uint32_t v;
    switch (f->kind) {
    case OER_K_SEQ:
        dec_seq(c, &c->m->types[f->arg], dst);
        break;
    case OER_K_SEQOF:
        dec_seqof(c, &c->m->types[f->arg], dst);
        break;
    case OER_K_ENUM:
        v = read_uint(c, 1);
        if ((v & 0x80u) != 0u) { // long form: value outside 0..127, unknown to this edition
            (void)oer_read(c, v & 0x7Fu);
            if ((v & 0x7Fu) == 0u) {
                oer_fail(c, OER_ERR_INVALID);
            }
            v = OER_ENUM_UNKNOWN;
        }
        if (dst != NULL) {
            *dst = (uint8_t)v;
        }
        break;
    case OER_K_U8:
    case OER_K_U16:
        v = read_uint(c, (f->kind == OER_K_U8) ? 1u : 2u);
        if (v < f->arg) {
            oer_fail(c, OER_ERR_INVALID);
        }
        if (dst != NULL && f->kind == OER_K_U8) {
            *dst = (uint8_t)v;
        } else if (dst != NULL) {
            *(uint16_t*)(void*)dst = (uint16_t)v;
        }
        break;
    case OER_K_FIXED:
        p = oer_read(c, f->arg);
        if (dst != NULL) {
            *(const uint8_t**)(void*)dst = p;
        }
        break;
    default: { // OER_K_VIEW
        size_t n = oer_read_len(c);
        if (n < f->arg || n > 0xFFFFu) {
            oer_fail(c, OER_ERR_INVALID);
        }
        p = oer_read(c, n);
        if (dst != NULL) {
            ((oer_view_t*)(void*)dst)->len = (uint16_t)n;
            ((oer_view_t*)(void*)dst)->ptr = p;
        }
        break;
    }
    }
}

//
// Cursor entry points used only by message layers (oer_read, oer_read_len and oer_read_additions
// above are entry points too)
//

uint32_t oer_read_quantity(oer_ctx_t* c) {
    size_t q = oer_read_len(c);
    if (q == 0u || q > 4u) {
        oer_fail(c, OER_ERR_INVALID);
        return 0;
    }
    return read_uint(c, q);
}

bool oer_read_ext_bit(oer_ctx_t* c) {
    return (read_preamble(c, 1) & 0x80000000u) != 0u;
}

oer_result_t oer_read_value_exact(oer_ctx_t* c, const oer_field_t* f, uint8_t* base, size_t n) {
    size_t len = c->len;
    size_t end = c->pos + n;
    oer_result_t rc;

    if (c->err != OER_OK) {
        return (oer_result_t)c->err;
    }
    if (n > len - c->pos) {
        oer_fail(c, OER_ERR_TRUNCATED);
        return OER_ERR_TRUNCATED;
    }
    c->len = end; // the value must not read past its open type
    c->over_bound = 0;
    dec_field(c, f, base);
    if (c->err == OER_OK && c->pos != end) {
        oer_fail(c, OER_ERR_INVALID); // octets left inside the open type
    }
    rc = (oer_result_t)c->err;
    if (rc == OER_ERR_BOUND) {
        c->err = OER_OK; // storing: a list did not fit; the message itself is fine
    } else if (rc == OER_OK && c->over_bound != 0u) {
        rc = OER_ERR_BOUND; // validating: valid, but a list is too long to be stored
    }
    c->len = len;
    c->pos = end;
    return rc;
}

//
// Read in place: accessors run on validated input only, so the context needs no real end
//
static void ref_ctx(oer_ctx_t* c, const oer_module_t* m, const uint8_t* p) {
    oer_read_init(c, m, p, 0xFFFFu);
}

oer_ref_t oer_ref_field(const oer_module_t* m, const oer_ref_t* seq, uint8_t k) {
    oer_ref_t r = {NULL, NULL, 0};
    oer_ctx_t c;
    const oer_type_t* t;
    const oer_field_t* f;
    uint32_t pre;
    uint8_t i;

    if (seq->p == NULL) {
        return r;
    }
    t = &m->types[seq->f->arg];
    f = &m->fields[t->first];
    ref_ctx(&c, m, seq->p);
    pre = read_preamble(&c, preamble_bits(&c, t));
    if ((t->flags & OER_F_EXTENSIBLE) != 0u) {
        pre <<= 1;
    }
    for (i = 0;; i++, f++) {
        bool present = true;
        if (f->opt != 0u) {
            present = (pre >> 31) != 0u;
            pre <<= 1;
        }
        if (i == k) {
            r.f = f;
            if (!present) {
                return r;
            }
            break;
        }
        if (present) {
            dec_field(&c, f, NULL);
        }
    }
    if (f->kind == OER_K_SEQOF) { // position on the first element
        r.left = (uint16_t)oer_read_quantity(&c);
        r.f = &m->fields[m->types[f->arg].first];
        if (r.left == 0u) {
            return r; // empty list (SIZE (0..)): no element, r.p stays NULL
        }
    }
    r.p = c.in + c.pos;
    return r;
}

void oer_ref_next(const oer_module_t* m, oer_ref_t* r) {
    oer_ctx_t c;
    if (r->left <= 1u) {
        r->p = NULL;
        r->left = 0;
        return;
    }
    ref_ctx(&c, m, r->p);
    dec_field(&c, r->f, NULL);
    r->p += c.pos;
    r->left--;
}

uint32_t oer_ref_uint(const oer_ref_t* r) {
    const uint8_t* p = r->p;
    if (p == NULL) {
        return 0;
    }
    if (r->f->kind == OER_K_U16) {
        return ((uint32_t)p[0] << 8) | p[1];
    }
    if (r->f->kind == OER_K_ENUM && (p[0] & 0x80u) != 0u) {
        return OER_ENUM_UNKNOWN;
    }
    return p[0];
}

oer_view_t oer_ref_view(const oer_ref_t* r) {
    oer_view_t v = {NULL, 0};
    oer_ctx_t c;
    if (r->p == NULL) {
        return v;
    }
    if (r->f->kind == OER_K_FIXED) {
        v.ptr = r->p;
        v.len = r->f->arg;
        return v;
    }
    ref_ctx(&c, NULL, r->p);
    v.len = (uint16_t)oer_read_len(&c);
    v.ptr = r->p + c.pos;
    return v;
}
#endif // OER_ENABLE_DECODE

//
// Encoder
//
#if OER_ENABLE_ENCODE

// number of octets needed for an unsigned value, at least 1
static size_t uint_octets(uint32_t v) {
    size_t n = 1;
    while ((v >>= 8) != 0u) {
        n++;
    }
    return n;
}

// room for the next n output octets; NULL if the buffer is too small
static uint8_t* write_space(oer_ctx_t* c, size_t n) {
    uint8_t* p = c->out + c->pos;
    if (c->err != OER_OK || n > c->len - c->pos) {
        oer_fail(c, OER_ERR_SPACE);
        return NULL;
    }
    c->pos += n;
    return p;
}

// big-endian unsigned in n octets
void oer_write_uint(oer_ctx_t* c, uint32_t v, size_t n) {
    uint8_t* p = write_space(c, n);
    if (p != NULL) {
        while (n-- != 0u) {
            p[n] = (uint8_t)v;
            v >>= 8;
        }
    }
}

// length determinant (X.696 8.6)
static void write_len(oer_ctx_t* c, size_t len) {
    if (len < 128u) {
        oer_write_uint(c, (uint32_t)len, 1);
    } else {
        size_t n = uint_octets((uint32_t)len);
        oer_write_uint(c, 0x80u | (uint32_t)n, 1);
        oer_write_uint(c, (uint32_t)len, n);
    }
}

void oer_write_bytes(oer_ctx_t* c, const uint8_t* src, size_t n) {
    uint8_t* p;
    if (src == NULL && n != 0u) {
        oer_fail(c, OER_ERR_VALUE);
        return;
    }
    p = write_space(c, n);
    if (p != NULL && n != 0u) {
        memcpy(p, src, n);
    }
}

// quantity field of a SEQUENCE OF (X.696 20)
static void write_quantity(oer_ctx_t* c, uint32_t n) {
    size_t q = uint_octets(n);
    write_len(c, q);
    oer_write_uint(c, n, q);
}

static void enc_field(oer_ctx_t* c, const oer_field_t* f, const uint8_t* base);

static void enc_seq(oer_ctx_t* c, const oer_type_t* t, const uint8_t* src) {
    const oer_field_t* f = &c->m->fields[t->first];
    unsigned bits = preamble_bits(c, t);
    size_t n = (bits + 7u) / 8u;
    uint32_t pre = 0; // extension bit is always 0: no additions in this edition
    unsigned i;

    for (i = 0; i < t->n; i++) {
        if (f[i].opt != 0u) {
            pre = (pre << 1) | (src[f[i].opt - 1u] != 0u ? 1u : 0u);
        }
    }
    if (n != 0u) {
        oer_write_uint(c, pre << (8u * n - bits), n);
    }
    for (i = 0; i < t->n; i++, f++) {
        if (f->opt == 0u || src[f->opt - 1u] != 0u) {
            enc_field(c, f, src);
        }
    }
}

static void enc_seqof(oer_ctx_t* c, const oer_type_t* t, const uint8_t* src) {
    uint32_t n = *src;
    uint32_t i;
    if (n < t->flags || n > t->n) {
        oer_fail(c, OER_ERR_VALUE);
        return;
    }
    write_quantity(c, n);
    for (i = 0; i < n; i++) {
        enc_field(c, &c->m->fields[t->first], src + t->items_off + i * t->elem_size);
    }
}

static void enc_field(oer_ctx_t* c, const oer_field_t* f, const uint8_t* base) {
    const uint8_t* src = base + f->off;
    uint32_t v;
    if (c->err != OER_OK) {
        return;
    }
    switch (f->kind) {
    case OER_K_SEQ:
        enc_seq(c, &c->m->types[f->arg], src);
        break;
    case OER_K_SEQOF:
        enc_seqof(c, &c->m->types[f->arg], src);
        break;
    case OER_K_ENUM:
    case OER_K_U8:
    case OER_K_U16:
        v = (f->kind == OER_K_U16) ? *(const uint16_t*)(const void*)src : *src;
        if ((f->kind == OER_K_ENUM && v > 127u) || (f->kind != OER_K_ENUM && v < f->arg)) {
            oer_fail(c, OER_ERR_VALUE);
        }
        oer_write_uint(c, v, (f->kind == OER_K_U16) ? 2u : 1u);
        break;
    case OER_K_FIXED:
        oer_write_bytes(c, *(const uint8_t* const*)(const void*)src, f->arg);
        break;
    default: { // OER_K_VIEW
        const oer_view_t* view = (const oer_view_t*)(const void*)src;
        if (view->len < f->arg) {
            oer_fail(c, OER_ERR_VALUE);
        }
        write_len(c, view->len);
        oer_write_bytes(c, view->ptr, view->len);
        break;
    }
    }
}

//
// Cursor entry points used only by message layers (oer_write_uint and oer_write_bytes above are
// entry points too)
//

void oer_write_value(oer_ctx_t* c, const oer_field_t* f, const uint8_t* base) {
    enc_field(c, f, base);
}

// encodes the value behind a 1-octet length placeholder and widens the length afterwards if needed
void oer_write_open(oer_ctx_t* c, const oer_field_t* f, const uint8_t* base) {
    size_t start = c->pos;
    size_t n;
    if (write_space(c, 1) == NULL) {
        return;
    }
    enc_field(c, f, base);
    if (c->err != OER_OK) {
        return;
    }
    n = c->pos - start - 1u;
    if (n < 128u) {
        c->out[start] = (uint8_t)n;
    } else {
        size_t q = uint_octets((uint32_t)n);
        if (write_space(c, q) == NULL) {
            return;
        }
        memmove(&c->out[start + 1u + q], &c->out[start + 1u], n);
        c->pos = start;
        write_len(c, n);
        c->pos += n;
    }
}

#endif // OER_ENABLE_ENCODE
