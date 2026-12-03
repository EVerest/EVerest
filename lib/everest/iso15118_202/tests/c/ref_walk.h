// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// Test helper for reading in place: walks every value of a scanned message through the
// generic cursor functions. With out != NULL it prints the same
// positional JSON as the struct dumper in oer_cli.c; it always returns a checksum so the
// fuzzer touches every byte the accessors read.
#pragma once

#include <stdio.h>

#include "oer.h"

static uint32_t walk_ref(const oer_module_t* s, const oer_ref_t* r, FILE* out) {
    uint32_t sum = 0;
    unsigned k;
    switch (r->f->kind) {
    case OER_K_SEQ: {
        const oer_type_t* t = &s->types[r->f->arg];
        if (out != NULL) {
            fputc('[', out);
        }
        for (k = 0; k < t->n; k++) {
            oer_ref_t sub = oer_ref_field(s, r, (uint8_t)k);
            if (out != NULL && k != 0u) {
                fputc(',', out);
            }
            if (sub.p == NULL) {
                if (out != NULL) {
                    fputs("null", out);
                }
            } else if (s->fields[t->first + k].kind == OER_K_SEQOF) {
                unsigned i = 0;
                if (out != NULL) {
                    fputc('[', out);
                }
                for (; sub.p != NULL; oer_ref_next(s, &sub), i++) {
                    if (out != NULL && i != 0u) {
                        fputc(',', out);
                    }
                    sum += walk_ref(s, &sub, out);
                }
                if (out != NULL) {
                    fputc(']', out);
                }
            } else {
                sum += walk_ref(s, &sub, out);
            }
        }
        if (out != NULL) {
            fputc(']', out);
        }
        break;
    }
    case OER_K_ENUM:
    case OER_K_U8:
    case OER_K_U16: {
        uint32_t v = oer_ref_uint(r);
        sum += v;
        if (out != NULL) {
            fprintf(out, "%u", (unsigned)v);
        }
        break;
    }
    default: { // FIXED, VIEW
        oer_view_t v = oer_ref_view(r);
        uint16_t i;
        if (out != NULL) {
            fputc('"', out);
        }
        for (i = 0; i < v.len; i++) {
            sum += v.ptr[i];
            if (out != NULL) {
                fprintf(out, "%02x", v.ptr[i]);
            }
        }
        if (out != NULL) {
            fputc('"', out);
        }
        break;
    }
    }
    return sum;
}

static uint32_t walk_msg(const ext202_set_t* s, const ext202_msg_t* m, FILE* out) {
    uint32_t sum = 0;
    uint8_t i;
    if (out != NULL) {
        fputc('[', out);
    }
    for (i = 0; i < s->n_exts; i++) {
        oer_ref_t r = ext202_ref(s, m, i);
        if (out != NULL && i != 0u) {
            fputc(',', out);
        }
        if (r.p == NULL) {
            if (out != NULL) {
                fputs("null", out);
            }
        } else {
            sum += walk_ref(&s->module, &r, out);
        }
    }
    if (out != NULL) {
        fputc(']', out);
    }
    return sum;
}
