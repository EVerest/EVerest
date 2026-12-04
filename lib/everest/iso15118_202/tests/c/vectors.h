// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// Test helper: load the annotated golden vectors (tests/vectors/<name>.hex).
#pragma once

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "enp_oer.h"
#include "esdp_oer.h"

static const char* const vector_names[] = {"esdp_res_secc", "esdp_req_evcc", "esdp_long_open_type",
                                           "enp_ev_stop_reason", "enp_grid"};
#define N_VECTORS (sizeof(vector_names) / sizeof(vector_names[0]))

static inline int hex_nibble(int c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

// returns the number of bytes, exits on error; '#' starts a comment
static inline size_t load_vector(const char* dir, const char* name, unsigned char* buf, size_t cap) {
    char path[512];
    FILE* f;
    int c;
    int hi = -1;
    int comment = 0;
    size_t n = 0;
    snprintf(path, sizeof(path), "%s/%s.hex", dir, name);
    f = fopen(path, "r");
    if (f == NULL) {
        fprintf(stderr, "cannot open %s\n", path);
        exit(2);
    }
    while ((c = fgetc(f)) != EOF) {
        int v;
        if (c == '#') {
            comment = 1;
        } else if (c == '\n') {
            comment = 0;
        }
        if (comment || (v = hex_nibble(c)) < 0) {
            continue;
        }
        if (hi < 0) {
            hi = v;
        } else if (n < cap) {
            buf[n++] = (unsigned char)(hi * 16 + v);
            hi = -1;
        }
    }
    fclose(f);
    return n;
}

static inline int is_enp(const char* name) {
    return strncmp(name, "enp", 3) == 0;
}

// the extension set a vector belongs to
static inline const ext202_set_t* vector_set(const char* name) {
    return is_enp(name) ? &enp_extension_set : &esdp_extension_set;
}
