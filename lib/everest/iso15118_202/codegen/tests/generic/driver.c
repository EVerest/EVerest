// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// Test driver for the generic module (test_generic.py): reads lines "<m|s> <hex>", decodes the value
// as Message (m) or Status (s), encodes it again and prints "<rc> <hex of the re-encoding or ->".
// Decoding reads in place; the value is rebuilt as structs whose lists point into static pools.
#include <stdio.h>
#include <string.h>

#include "gen_oer.h"

static size_t from_hex(const char* s, uint8_t* out, size_t cap) {
    size_t n = 0;
    unsigned v;
    while (n < cap && sscanf(s + 2u * n, "%2x", &v) == 1) {
        out[n++] = (uint8_t)v;
    }
    return n;
}

static void print_result(oer_result_t rc, const uint8_t* buf, size_t len) {
    size_t i;
    printf("%d ", (int)rc);
    if (rc != OER_OK) {
        printf("-");
    }
    for (i = 0; rc == OER_OK && i < len; i++) {
        printf("%02x", buf[i]);
    }
    printf("\n");
    fflush(stdout);
}

// the list elements of one value (the input is at most 16384 octets, every element takes at least one)
static gen_item_t items[16384];
static gen_kind_t kinds[16384];
static uint16_t ports[16384];

static gen_message_t message_from_ref(const gen_message_ref_t* r) {
    gen_message_t v;
    gen_item_ref_t it;
    size_t n_items = 0, n_kinds = 0;
    memset(&v, 0, sizeof(v));
    v.id = gen_message_id(r);
    v.kind = gen_message_kind(r);
    v.has_name = gen_message_has_name(r);
    v.name = gen_message_name(r);
    v.digest = gen_message_digest(r);
    v.items.items = &items[0];
    for (it = gen_message_items(r); it.r.p != NULL; gen_next(&it.r)) {
        gen_item_t* x = &items[n_items++];
        memset(x, 0, sizeof(*x));
        x->tag = gen_item_tag(&it);
        x->has_flags = gen_item_has_flags(&it);
        if (x->has_flags) {
            oer_ref_t k;
            x->flags.items = &kinds[n_kinds];
            for (k = gen_item_flags(&it); k.p != NULL; gen_next(&k)) {
                kinds[n_kinds++] = (gen_kind_t)oer_ref_uint(&k);
                x->flags.count++;
            }
        }
        x->has_inner = gen_item_has_inner(&it);
        if (x->has_inner) {
            gen_inner_ref_t in = gen_item_inner(&it);
            x->inner.a = gen_inner_a(&in);
            x->inner.b = gen_inner_b(&in);
        }
    }
    v.items.count = (uint16_t)n_items;
    v.level = gen_message_level(r);
    return v;
}

static gen_status_t status_from_ref(const gen_status_ref_t* r) {
    gen_status_t v;
    size_t n = 0;
    memset(&v, 0, sizeof(v));
    v.code = gen_status_code(r);
    v.text = gen_status_text(r);
    v.port = gen_status_port(r);
    v.has_ports = gen_status_has_ports(r);
    if (v.has_ports) {
        oer_ref_t p;
        v.ports.items = ports;
        for (p = gen_status_ports(r); p.p != NULL; gen_next(&p)) {
            ports[n++] = (uint16_t)oer_ref_uint(&p);
        }
        v.ports.count = (uint16_t)n;
    }
    v.has_label = gen_status_has_label(r);
    v.label = gen_status_label(r);
    return v;
}

int main(void) {
    static char line[65536];
    static uint8_t in[16384], out[16384];
    while (fgets(line, sizeof line, stdin) != NULL) {
        size_t len, out_len = 0;
        oer_result_t rc;
        line[strcspn(line, "\r\n")] = '\0';
        len = from_hex(line + 2, in, sizeof in);
        if (line[0] == 'm') {
            gen_message_ref_t r;
            rc = gen_message_decode(in, len, &r);
            if (rc == OER_OK) {
                gen_message_t v = message_from_ref(&r);
                rc = gen_message_encode(&v, out, sizeof out, &out_len);
            }
        } else {
            gen_status_ref_t r;
            rc = gen_status_decode(in, len, &r);
            if (rc == OER_OK) {
                gen_status_t v = status_from_ref(&r);
                rc = gen_status_encode(&v, out, sizeof out, &out_len);
            }
        }
        print_result(rc, out, out_len);
    }
    return 0;
}
