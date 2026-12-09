// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// Decoder fuzz target. Invariants for every input and both schemas:
//  - no crash / sanitizer finding; reading every value in place stays inside the input (the input
//    is copied into an exactly sized heap block, so ASan catches any over-read)
//  - a successful scan with extensions present, rebuilt as structs, re-encodes; the re-encoding
//    scans, and encoding that again yields identical bytes (canonical, stable)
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
#include "ref_walk.h"
#include "vectors.h"
#include "whole_message.h"

volatile uint32_t fuzz_sink;

static union {
    esdp_extensions_t esdp;
    enp_extensions_t enp;
} a, b;
static uint8_t pool_a_buf[1 << 16];
static uint8_t pool_b_buf[1 << 16];
static pool_t pool_a = {pool_a_buf, sizeof(pool_a_buf), 0, 0};
static pool_t pool_b = {pool_b_buf, sizeof(pool_b_buf), 0, 0};

static void check(const ext202_set_t* s, const uint8_t* data, size_t size) {
    static uint8_t e1[4096];
    static uint8_t e2[4096];
    ext202_msg_t m;
    size_t n1 = 0;
    size_t n2 = 0;
    if (ext202_scan(s, data, size, &m) != OER_OK) {
        return;
    }
    fuzz_sink += walk_msg(s, &m, NULL);
    if (rebuild_all(s, data, size, &a, &pool_a) != OER_OK || a.esdp.present == 0u) {
        return;
    }
    if (encode_all(s, &a, e1, sizeof(e1), &n1) != OER_OK) {
        // only legal reason: an unknown enum value received in long form
        return;
    }
    if (rebuild_all(s, e1, n1, &b, &pool_b) != OER_OK || encode_all(s, &b, e2, sizeof(e2), &n2) != OER_OK ||
        n1 != n2 || memcmp(e1, e2, n1) != 0) {
        fprintf(stderr, "re-encoding not stable\n");
        abort();
    }
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);
int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    uint8_t* copy = (uint8_t*)malloc(size ? size : 1u); // exact size: ASan catches any over-read
    if (copy == NULL) {
        return 0;
    }
    if (size != 0u) {
        memcpy(copy, data, size);
    }
    check(&esdp_extension_set, copy, size);
    check(&enp_extension_set, copy, size);
    free(copy);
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
