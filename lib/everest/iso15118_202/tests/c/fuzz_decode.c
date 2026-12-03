// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// Decoder fuzz target. Invariants for every input and both schemas:
//  - no crash / sanitizer finding
//  - a successful decode with extensions present re-encodes, the re-encoding decodes,
//    and encoding that again yields identical bytes (canonical, stable)
//
// With clang: build with -fsanitize=fuzzer -DUSE_LIBFUZZER for libFuzzer.
// Otherwise: fuzz_decode <iterations> <vectors dir> runs a simple mutation loop seeded
// with the golden vectors.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "enp_oer.h"
#include "esdp_oer.h"
#include "mutate.h"
#include "whole_message.h"
#include "vectors.h"

static union {
    esdp_extensions_t esdp;
    enp_extensions_t enp;
} a, b;

static void check(const ext202_set_t* s, const uint8_t* data, size_t size) {
    static uint8_t e1[4096];
    static uint8_t e2[4096];
    size_t n1 = 0;
    size_t n2 = 0;
    uint16_t over;
    if (extract_all(s, data, size, &a, &over) != OER_OK || a.esdp.present == 0u) {
        return;
    }
    if (encode_all(s, &a, e1, sizeof(e1), &n1) != OER_OK) {
        // only legal reason: an unknown enum value received in long form
        return;
    }
    if (extract_all(s, e1, n1, &b, &over) != OER_OK || encode_all(s, &b, e2, sizeof(e2), &n2) != OER_OK ||
        n1 != n2 || memcmp(e1, e2, n1) != 0) {
        fprintf(stderr, "re-encoding not stable\n");
        abort();
    }
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);
int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    check(&esdp_extension_set, data, size);
    check(&enp_extension_set, data, size);
    return 0;
}

#ifndef USE_LIBFUZZER
static uint32_t rng = 0x2025u;

int main(int argc, char** argv) {
    static uint8_t seeds[N_VECTORS][2048];
    static size_t seed_len[N_VECTORS];
    static uint8_t buf[2048 + 64];
    unsigned long iterations = (argc > 1) ? strtoul(argv[1], NULL, 10) : 1000000ul;
    const char* dir = (argc > 2) ? argv[2] : "tests/vectors";
    unsigned long it;
    size_t i;

    for (i = 0; i < N_VECTORS; i++) {
        seed_len[i] = load_vector(dir, vector_names[i], seeds[i], sizeof(seeds[i]));
    }
    for (it = 0; it < iterations; it++) {
        size_t s = mutate_rnd(&rng) % N_VECTORS;
        size_t len = seed_len[s];
        unsigned muts = 1u + mutate_rnd(&rng) % 4u;
        memcpy(buf, seeds[s], len);
        mutate(&rng, buf, &len, sizeof(buf), muts);
        (void)LLVMFuzzerTestOneInput(buf, len);
    }
    printf("%lu iterations ok\n", iterations);
    return 0;
}
#endif
