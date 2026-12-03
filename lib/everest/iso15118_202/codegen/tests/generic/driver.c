// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// Test driver for the generic module (test_generic.py): reads lines "<m|s> <hex>", decodes the value
// as Message (m) or Status (s), encodes it again and prints "<rc> <hex of the re-encoding or ->".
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

int main(void) {
    static char line[8192];
    static uint8_t in[4096], out[4096];
    while (fgets(line, sizeof line, stdin) != NULL) {
        size_t len, out_len = 0;
        oer_result_t rc;
        line[strcspn(line, "\r\n")] = '\0';
        len = from_hex(line + 2, in, sizeof in);
        if (line[0] == 'm') {
            gen_message_t v;
            rc = gen_message_decode(in, len, &v);
            if (rc == OER_OK) {
                rc = gen_message_encode(&v, out, sizeof out, &out_len);
            }
        } else {
            gen_status_t v;
            rc = gen_status_decode(in, len, &v);
            if (rc == OER_OK) {
                rc = gen_status_encode(&v, out, sizeof out, &out_len);
            }
        }
        print_result(rc, out, out_len);
    }
    return 0;
}
