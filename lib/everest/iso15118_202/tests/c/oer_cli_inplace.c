// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// Read-in-place counterpart of oer_cli.c (same line protocol and JSON dump): scan, then walk every
// value in place. <present> is everything scanned, <oversized> the oversized extensions (which are
// still read here, completely). The re-encoding column is always "-".
#include <stdio.h>
#include <string.h>

#include "enp_oer.h"
#include "esdp_oer.h"
#include "ref_walk.h"
#include "vectors.h" // hex_nibble

int main(void) {
    static char line[1 << 17];
    static uint8_t in[1 << 16];

    while (fgets(line, sizeof(line), stdin) != NULL) {
        char* hex = strchr(line, ' ');
        const ext202_set_t* s;
        ext202_msg_t m;
        size_t n = 0;
        oer_result_t rc;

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
        printf("%d %u %u - ", (int)rc, m.present, m.oversized);
        (void)walk_msg(s, &m, stdout);
        putchar('\n');
        fflush(stdout);
    }
    return 0;
}
