// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// ISO 15118-202 extension lists, see ext202.h. The list structure is read and written with the
// generic cursor functions of oer.c (oer_cursor.h); the values themselves are handled there too.
//
// Map: ext202_scan (step 1) -> ext202_extract / ext202_ref (step 2)
//      ext202_encode_begin -> ext202_encode_add (per extension) -> ext202_encode_end
#include "ext202.h"
#include "oer_cursor.h"

#include <string.h>

//
// Decoder
//
#if OER_ENABLE_DECODE

// index of the ExtensionSet entry with this extensionID, or -1
static int find(const ext202_set_t* s, const uint8_t* id) {
    uint8_t i;
    for (i = 0; i < s->n_exts; i++) {
        if (memcmp(id, s->exts[i].id, 16) == 0) {
            return i;
        }
    }
    return -1;
}

oer_result_t ext202_scan(const ext202_set_t* s, const uint8_t* buf, size_t len, ext202_msg_t* m) {
    oer_ctx_t c;
    bool list_ext;
    uint32_t count;

    memset(m, 0, sizeof(*m));
    m->buf = buf;
    if (len > 0xFFFFu || s->n_exts > EXT202_MAX_EXTS) {
        return OER_ERR_INVALID; // off[] holds 16-bit offsets, one per extension
    }
    oer_read_init(&c, &s->module, buf, len);
    list_ext = oer_read_ext_bit(&c); // <Module>Extensions preamble
    count = oer_read_quantity(&c);   // the list, SIZE (1..MAX)
    if (count == 0u) {
        oer_fail(&c, OER_ERR_INVALID);
    }
    while (count-- != 0u && c.err == OER_OK) {
        bool elem_ext = oer_read_ext_bit(&c);  // <Module>Extension preamble
        const uint8_t* id = oer_read(&c, 16); // extensionID
        size_t at = c.pos;                  // extensionValue: open type
        size_t n = oer_read_len(&c);
        uint16_t bit;
        int i;

        if (c.err != OER_OK) {
            break;
        }
        i = find(s, id);
        bit = (uint16_t)(i < 0 ? 0u : 1u << i);
        if (i < 0 || (m->present & bit) != 0u) {
            (void)oer_read(&c, n); // unknown (V2G202-0047) or not the first occurrence (V2G202-0043): skip
        } else {
            oer_result_t rc = oer_read_value_exact(&c, &s->exts[i].value, NULL, n); // validate only
            m->off[i] = (uint16_t)at;
            if (rc == OER_OK || rc == OER_ERR_BOUND) {
                m->present = (uint16_t)(m->present | bit);
            }
            if (rc == OER_ERR_BOUND) {
                m->oversized = (uint16_t)(m->oversized | bit); // valid, but a list exceeds its bound
            }
        }
        if (elem_ext) {
            oer_read_additions(&c);
        }
    }
    if (list_ext) {
        oer_read_additions(&c);
    }
    if (c.err == OER_OK && c.pos != len) {
        oer_fail(&c, OER_ERR_INVALID); // trailing octets
    }
    if (c.err != OER_OK) {
        m->present = 0;
        m->oversized = 0;
    }
    return (oer_result_t)c.err;
}

// a cursor on the value of scanned extension i; returns the open type's length
static size_t open_extension(oer_ctx_t* c, const ext202_set_t* s, const ext202_msg_t* m, uint8_t i) {
    oer_read_init(c, &s->module, m->buf + m->off[i], 0xFFFFu); // scanned already: no real end needed
    return oer_read_len(c);
}

oer_result_t ext202_extract(const ext202_set_t* s, const ext202_msg_t* m, uint8_t i, void* out) {
    uint16_t bit = (uint16_t)(1u << i);
    oer_ctx_t c;
    size_t n;

    if (i >= s->n_exts || (m->present & bit) == 0u) {
        return OER_ERR_ABSENT;
    }
    if ((m->oversized & bit) != 0u) {
        return OER_ERR_BOUND; // a list does not fit the struct
    }
    n = open_extension(&c, s, m, i);
    return oer_read_value_exact(&c, &s->exts[i].value, (uint8_t*)out, n);
}

oer_ref_t ext202_ref(const ext202_set_t* s, const ext202_msg_t* m, uint8_t i) {
    oer_ref_t r = {NULL, NULL, 0};
    oer_ctx_t c;

    if (i >= s->n_exts) {
        return r;
    }
    r.f = &s->exts[i].value;
    if ((m->present & (1u << i)) != 0u) {
        (void)open_extension(&c, s, m, i);
        r.p = c.in + c.pos;
    }
    return r;
}

#endif // OER_ENABLE_DECODE

//
// Encoder
//
#if OER_ENABLE_ENCODE

// <Module>Extensions preamble (no additions) and the list's quantity field: always 01 nn, as there
// are at most 16 extensions; nn is filled in by ext202_encode_end
#define LIST_HEAD_LEN 3u
#define COUNT_AT 2u

oer_result_t ext202_encode_begin(ext202_encoder_t* e, const ext202_set_t* s, uint8_t* buf, size_t cap) {
    memset(e, 0, sizeof(*e));
    e->set = s;
    e->buf = buf;
    e->cap = cap;
    if (cap < LIST_HEAD_LEN) {
        e->err = OER_ERR_SPACE;
    } else {
        buf[0] = 0x00u; // <Module>Extensions preamble
        buf[1] = 0x01u; // quantity: one octet follows
        buf[COUNT_AT] = 0x00u;
        e->len = LIST_HEAD_LEN;
    }
    return (oer_result_t)e->err;
}

oer_result_t ext202_encode_add(ext202_encoder_t* e, uint8_t i, const void* value) {
    uint16_t bit;
    oer_ctx_t c;

    if (e->err != OER_OK) {
        return (oer_result_t)e->err;
    }
    bit = (uint16_t)((i < e->set->n_exts) ? (1u << i) : 0u);
    if (bit == 0u || (e->added & bit) != 0u) {
        e->err = OER_ERR_VALUE; // unknown, or added already: an extension is sent once
        return OER_ERR_VALUE;
    }
    oer_write_init(&c, &e->set->module, e->buf, e->cap);
    c.pos = e->len;
    oer_write_uint(&c, 0, 1);                      // <Module>Extension preamble
    oer_write_bytes(&c, e->set->exts[i].id, 16);   // extensionID
    oer_write_open(&c, &e->set->exts[i].value, (const uint8_t*)value); // extensionValue
    e->err = c.err;
    if (c.err == OER_OK) {
        e->len = c.pos;
        e->added = (uint16_t)(e->added | bit);
        e->count++;
    }
    return (oer_result_t)e->err;
}

oer_result_t ext202_encode_end(ext202_encoder_t* e, size_t* out_len) {
    if (e->err == OER_OK && e->count == 0u) {
        e->err = OER_ERR_VALUE; // SIZE (1..MAX)
    }
    if (e->err == OER_OK) {
        e->buf[COUNT_AT] = e->count;
    }
    *out_len = (e->err == OER_OK) ? e->len : 0u;
    return (oer_result_t)e->err;
}

#endif // OER_ENABLE_ENCODE
