// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// Table-driven Canonical-OER (ITU-T X.696) codec runtime. Generic: it knows OER and the
// descriptor tables, nothing about ISO 15118-202 (that layer is ext202.h).
//
// The generated code (oer202-gen, backend c: <module>_oer.[ch]) provides plain C structs and
// const descriptor tables; this runtime interprets the tables. No dynamic memory,
// no static RAM, no stdio.
//
// Decoding validates the input and then reads values in place (oer_ref_*): nothing is copied, and
// lists of any length can be read. Encoding takes plain C structs whose strings and lists point to
// the caller's data: a list is {const T* items; uint16_t count}, so its elements can live anywhere,
// e.g. in const tables.
//
// The runtime only uses the table offsets, never a struct type: the descriptor tables are the
// whole interface between generated code and runtime.
//
// This header is what applications and generated headers need. The cursor that message layers
// (ext202.c) and generated modules without a profile read and write with is in oer_cursor.h.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef OER_ENABLE_ENCODE
#define OER_ENABLE_ENCODE 1
#endif
#ifndef OER_ENABLE_DECODE
#define OER_ENABLE_DECODE 1
#endif

typedef enum {
    OER_OK = 0,
    OER_ERR_TRUNCATED, // decode: input ends before the encoding does
    OER_ERR_INVALID,   // decode: malformed encoding (length, padding bits, range, empty list, ...)
    OER_ERR_SPACE,     // encode: output buffer too small
    OER_ERR_VALUE      // encode: value not encodable (count out of range, NULL pointer, enum > 127, ...)
} oer_result_t;

// Zero-copy view of an OCTET STRING / UTF8String. On decode it points into the input buffer.
typedef struct {
    const uint8_t* ptr;
    uint16_t len;
} oer_view_t;

// Read (oer_ref_uint) for ENUMERATED values received in the long form, i.e. unknown values >= 128.
#define OER_ENUM_UNKNOWN 0xFFu

//
// Descriptor tables, written by the generator
//

enum {
    OER_K_SEQ,   // SEQUENCE, arg = type index
    OER_K_SEQOF, // SEQUENCE OF, arg = type index, stored as {const T* items; uint16_t count}
    OER_K_ENUM,  // ENUMERATED stored as uint8_t
    OER_K_U8,    // INTEGER (arg..255) stored as uint8_t
    OER_K_U16,   // INTEGER (arg..65535) stored as uint16_t
    OER_K_FIXED, // OCTET STRING (SIZE (arg)) stored as const uint8_t *
    OER_K_VIEW   // UTF8String / OCTET STRING (SIZE (arg..MAX)) stored as oer_view_t
};

#define OER_F_EXTENSIBLE 0x01u

// one value: a SEQUENCE component or a list element
typedef struct {
    uint8_t kind;
    uint8_t opt;  // 0, or 1 + offset of the `bool has_<field>` flag in the parent struct
    uint16_t off; // offset of the field in the parent struct
    uint16_t arg;
} oer_field_t;

// one SEQUENCE or SEQUENCE OF
typedef struct {
    uint8_t kind;       // OER_K_SEQ or OER_K_SEQOF
    uint8_t flags;      // SEQ: OER_F_EXTENSIBLE; SEQOF: minimum count
    uint8_t n;          // SEQ: number of fields; SEQOF: maximum count, 0 = no upper bound (MAX)
    uint8_t first;      // SEQ: index of the first field; SEQOF: index of the element field
    uint16_t count_off; // SEQOF: offset of `count` in the list struct (`items` is at 0)
    uint16_t elem_size; // SEQOF: sizeof(items[0])
} oer_type_t;

// The types of one ASN.1 module (e.g. ESDPExtensions) as descriptor tables. For the 202 modules
// the generated code embeds it in the ExtensionSet: esdp_extension_set.module.
typedef struct {
    const oer_field_t* fields;
    const oer_type_t* types;
} oer_module_t;

#if OER_ENABLE_DECODE
//
// Read values in place from validated input
//

// Cursor on one encoded value. p == NULL: absent / end of list.
typedef struct {
    const uint8_t* p;
    const oer_field_t* f; // descriptor of the value at p
    uint16_t left;        // list element: elements left including this one (= count at the first)
} oer_ref_t;

// field k of the SEQUENCE at seq; a SEQUENCE OF field yields its first element
oer_ref_t oer_ref_field(const oer_module_t* m, const oer_ref_t* seq, uint8_t k);
void oer_ref_next(const oer_module_t* m, oer_ref_t* r);
uint32_t oer_ref_uint(const oer_ref_t* r); // ENUMERATED / INTEGER
oer_view_t oer_ref_view(const oer_ref_t* r); // OCTET STRING / UTF8String
#endif

#ifdef __cplusplus
}
#endif
