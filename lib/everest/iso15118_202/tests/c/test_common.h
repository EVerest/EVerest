// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// Shared by the C and C++ unit tests: CHECK with its counters, string views, and the extension IDs,
// address and message that several tests build by hand.
#pragma once

#include <stdio.h>
#include <string.h>

#include "oer.h"

static int failures;
static int checks;

#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(cond)) {                                                                                                 \
            failures++;                                                                                                \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                                     \
        }                                                                                                              \
    } while (0)

// prints "<name>: N checks, M failures"; the exit code of main
static inline int check_summary(const char* name) {
    printf("%s: %d checks, %d failures\n", name, checks, failures);
    return failures != 0;
}

static inline oer_view_t str_view(const char* s) {
    oer_view_t v;
    v.ptr = (const uint8_t*)s;
    v.len = (uint16_t)strlen(s);
    return v;
}

static inline int view_eq(oer_view_t v, const char* s) {
    return v.len == strlen(s) && memcmp(v.ptr, s, v.len) == 0;
}

// extension IDs: Charging Interface, Electrical Charging System
#define CI_ID 0x3E, 0xAE, 0x3D, 0xCB, 0xE9, 0x55, 0x4A, 0x1D, 0x84, 0xC6, 0xB4, 0xEE, 0xF8, 0x64, 0x60, 0xF3
#define ECS_ID 0x25, 0x99, 0x2A, 0xFF, 0x1A, 0x58, 0x45, 0x5F, 0xAF, 0xFD, 0xE5, 0x8E, 0xB6, 0xF3, 0x26, 0x00

// fe80::1
#define ADDR_FE80_1 0xFE, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x01

// ESDP extension list: 9 charging systems (> ESDP_ELECTRICAL_CHARGING_SYSTEMS_MAX_COUNT, 8), so
// oversized for extract but valid OER, followed by a valid Charging Interface (FF, connector-plug)
#define OVERSIZED_ECS_MSG                                                                                              \
    0x00, 0x01, 0x02, 0x00, ECS_ID, 0x0C, 0x00, 0x01, 0x09, 1, 2, 3, 10, 11, 12, 20, 30, 31, 0x00, CI_ID, 0x03, 0x00,  \
        0x0D, 0x01
