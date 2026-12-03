// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// ISO 15118-202 extension lists on top of the generic OER runtime (oer.h).
//
// Both 202 modules carry their data the same way:
//   ESDPExtensions ::= SEQUENCE { esdpExtensionsList SEQUENCE (SIZE (1..MAX)) OF ESDPExtension, ... }
//   ESDPExtension  ::= SEQUENCE { extensionID  EXTENSION.&id   -- OCTET STRING (SIZE (16)), a UUID
//                                 extensionValue EXTENSION.&Type -- open type, selected by the ID
//                                 ... }
// and the module's ExtensionSet says which type belongs to which UUID (ENP: the same with
// enpExtensionsList). This layer walks such a list; the values are handled by oer.c.
//
// Receiving takes two steps:
//   1. ext202_scan: validate the whole list once and note what arrived and where (ext202_msg_t).
//   2. per extension, as needed: ext202_extract copies it into its own struct, or ext202_ref
//      returns a cursor to read it in place (oer_ref_*).
//
// Sending works the same way round: ext202_encode_begin, ext202_encode_add per extension (each
// from its own struct), ext202_encode_end.
//
// Rules of 202 applied here: only the first occurrence of an extension is used (V2G202-0043),
// unknown extension IDs are skipped (V2G202-0047).
#pragma once

#include "oer.h"

#ifdef __cplusplus
extern "C" {
#endif

// maximum number of extensions per module (ESDP has 10, ENP 6); sizes ext202_msg_t.off[]
#ifndef EXT202_MAX_EXTS
#define EXT202_MAX_EXTS 10
#endif
#if EXT202_MAX_EXTS > 16
#error "EXT202_MAX_EXTS: the present / oversized bit masks have 16 bits"
#endif

// One entry of the ExtensionSet.
typedef struct {
    uint8_t id[16];    // extensionID (UUID)
    oer_field_t value; // extensionValue, read from / written to the extension's own struct (off 0)
} ext202_ext_t;

// A module's ExtensionSet: what one extension list may contain. Entry i is bit i.
// The module's type tables are embedded by value: one const object per module stays in read-only
// memory on every target (a separate 8-byte object lands in writable small data on PowerPC EABI).
typedef struct {
    oer_module_t module; // where the extension types are described
    const ext202_ext_t* exts;
    uint8_t n_exts;      // at most 16 (the bit masks)
} ext202_set_t;

#if OER_ENABLE_ENCODE
// Encoding one extension at a time, so only the struct of the extension being added has to exist:
//   ext202_encode_begin(&e, set, buf, cap);
//   ext202_encode_add(&e, i, &value_of_extension_i);   (any order, each extension at most once)
//   ext202_encode_end(&e, &len);
// Errors are sticky: the first one is kept and returned by every later call, so checking the result
// of ext202_encode_end is enough.
typedef struct {
    const ext202_set_t* set;
    uint8_t* buf;
    size_t cap;
    size_t len;     // octets written so far
    uint16_t added; // bit i: extension i was added
    uint8_t count;  // extensions added
    uint8_t err;    // oer_result_t: the first error
} ext202_encoder_t;

oer_result_t ext202_encode_begin(ext202_encoder_t* e, const ext202_set_t* s, uint8_t* buf, size_t cap);
// Adds extension i; value is the extension's own struct (or enum). Adding one twice: OER_ERR_VALUE.
oer_result_t ext202_encode_add(ext202_encoder_t* e, uint8_t i, const void* value);
// Completes the list. No extension added: OER_ERR_VALUE (SIZE (1..MAX)). *out_len is 0 on error.
oer_result_t ext202_encode_end(ext202_encoder_t* e, size_t* out_len);
#endif

#if OER_ENABLE_DECODE
// What ext202_scan found. Valid while the scanned buffer stays unchanged.
typedef struct {
    uint16_t present;   // bit i: extension i was received (first occurrence) and is valid
    uint16_t oversized; // bit i: present, but a list is longer than its local bound: extract gives
                        // OER_ERR_BOUND, reading in place works for all of it
    const uint8_t* buf;
    uint16_t off[EXT202_MAX_EXTS]; // where extension i's open type starts in buf
} ext202_msg_t;

// Step 1: validates the whole list. On error nothing is present.
oer_result_t ext202_scan(const ext202_set_t* s, const uint8_t* buf, size_t len, ext202_msg_t* m);

// Step 2, copy: decodes extension i into out, the extension's own struct (zeroed by the caller).
// Strings are views into the scanned buffer. OER_ERR_ABSENT: not received; OER_ERR_BOUND: oversized.
oer_result_t ext202_extract(const ext202_set_t* s, const ext202_msg_t* m, uint8_t i, void* out);

// Step 2, in place: cursor on extension i's value; .p == NULL if it was not received.
oer_ref_t ext202_ref(const ext202_set_t* s, const ext202_msg_t* m, uint8_t i);
#endif

#ifdef __cplusplus
}
#endif
