// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// The built-in mutation loop of the fuzz targets (used without libFuzzer): xorshift random numbers and
// byte-level mutations of a valid seed.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static inline uint32_t mutate_rnd(uint32_t* state) {
    *state ^= *state << 13;
    *state ^= *state >> 17;
    *state ^= *state << 5;
    return *state;
}

// n random mutations of buf[0..*len); cap is the size of buf
static inline void mutate(uint32_t* rng, uint8_t* buf, size_t* len, size_t cap, unsigned n) {
    static const uint8_t interesting[] = {0x00, 0x01, 0x7F, 0x80, 0x81, 0x82, 0x84, 0xFF};
    unsigned k;
    for (k = 0; k < n; k++) {
        size_t pos = (*len != 0u) ? mutate_rnd(rng) % *len : 0u;
        switch (mutate_rnd(rng) % 6u) {
        case 0: // bit flip
            buf[pos] ^= (uint8_t)(1u << (mutate_rnd(rng) % 8u));
            break;
        case 1: // random byte
            buf[pos] = (uint8_t)mutate_rnd(rng);
            break;
        case 2: // a byte that means something in OER: 0, 1, length forms, ...
            buf[pos] = interesting[mutate_rnd(rng) % sizeof(interesting)];
            break;
        case 3: // truncate
            *len = pos;
            break;
        case 4: // delete a byte
            if (*len != 0u) {
                memmove(&buf[pos], &buf[pos + 1u], *len - pos - 1u);
                (*len)--;
            }
            break;
        default: // insert a byte
            if (*len < cap - 1u) {
                memmove(&buf[pos + 1u], &buf[pos], *len - pos);
                buf[pos] = (uint8_t)mutate_rnd(rng);
                (*len)++;
            }
            break;
        }
    }
}
