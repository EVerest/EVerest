// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// Fuzz target for scan + read in place. Invariant: for every input that scans, walking every
// value through the cursor accessors stays inside the input (checked by ASan, the input is
// copied into an exactly sized heap block) and never crashes.
//
// With clang: -fsanitize=fuzzer -DUSE_LIBFUZZER. Otherwise: fuzz_inplace <iterations> <vectors dir>.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "enp_oer.h"
#include "esdp_oer.h"
#include "mutate.h"
#include "ref_walk.h"
#include "vectors.h"

volatile uint32_t fuzz_sink;

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);
int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    uint8_t* copy = (uint8_t*)malloc(size ? size : 1u); // exact size: ASan catches any over-read
    ext202_msg_t m;
    if (copy == NULL) {
        return 0;
    }
    if (size != 0u) {
        memcpy(copy, data, size);
    }
    if (ext202_scan(&esdp_extension_set, copy, size, &m) == OER_OK) {
        fuzz_sink += walk_msg(&esdp_extension_set, &m, NULL);
    }
    if (ext202_scan(&enp_extension_set, copy, size, &m) == OER_OK) {
        fuzz_sink += walk_msg(&enp_extension_set, &m, NULL);
    }
    free(copy);
    return 0;
}

#ifndef USE_LIBFUZZER
static uint32_t rng = 0x202u;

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
