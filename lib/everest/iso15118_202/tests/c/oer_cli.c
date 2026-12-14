// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// Host-only test driver for differential tests against the Python oracles.
//
// stdin, one request per line:   <esdp|enp> <hex>
// stdout, one response per line: <rc> <present> <re-encoded hex or -> <json>
//
// <rc> and <present> are the scan's. <json> is read in place (ref_walk.h), a positional dump:
// SEQUENCE -> array of fields (absent OPTIONAL -> null), SEQUENCE OF -> array,
// ENUMERATED/INTEGER -> number, strings -> hex string, top level -> array with one entry per
// extension slot (null if not present). The re-encoding encodes the message rebuilt as structs
// (whole_message.h).
#include <stdio.h>
#include <string.h>

#include "enp_oer.h"
#include "esdp_oer.h"
#include "ref_walk.h"
#include "vectors.h" // hex_nibble
#include "whole_message.h"

static union {
    esdp_extensions_t esdp;
    enp_extensions_t enp;
} ext; // the whole message, rebuilt

int main(void) {
    static char line[1 << 17];
    static uint8_t in[1 << 16];
    static uint8_t out[1 << 16];
    static uint8_t pool_buf[1 << 18];
    pool_t pool = {pool_buf, sizeof(pool_buf), 0, 0};

    while (fgets(line, sizeof(line), stdin) != NULL) {
        char* hex = strchr(line, ' ');
        const ext202_set_t* s;
        ext202_msg_t m;
        size_t n = 0;
        size_t out_len = 0;
        oer_result_t rc;
        unsigned i;

        if (hex == NULL) {
            continue;
        }
        *hex++ = '\0';
        s = (strcmp(line, "enp") == 0) ? &enp_extension_set : &esdp_extension_set;
        while (hex_nibble(hex[0]) >= 0 && hex_nibble(hex[1]) >= 0 && n < sizeof(in)) {
            in[n++] = (uint8_t)(hex_nibble(hex[0]) * 16 + hex_nibble(hex[1]));
            hex += 2;
        }

        rc = ext202_scan(s, in, n, &m);
        printf("%d %u ", (int)rc, m.present);
        if (rc == OER_OK && m.present != 0u && rebuild_all(s, in, n, &ext, &pool) == OER_OK &&
            encode_all(s, &ext, out, sizeof(out), &out_len) == OER_OK) {
            for (i = 0; i < out_len; i++) {
                printf("%02x", out[i]);
            }
        } else {
            putchar('-');
        }
        putchar(' ');
        (void)walk_msg(s, &m, stdout);
        putchar('\n');
        fflush(stdout);
    }
    return 0;
}
