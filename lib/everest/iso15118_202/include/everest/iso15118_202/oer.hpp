// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// C++ side of the runtime, shared by all modules generated with oer202-gen --backend cpp: the result
// type and the marker for unknown ENUMERATED values.
//
// The generated C++ value types (std::string, std::vector, std::optional) are converted to and
// from the generated C structs inside the library; oer.c does the actual encoding and decoding.
// The C API is not part of the public interface (the conversion helpers are in src/oer_detail.hpp).
#pragma once

#include <cstdint>

namespace iso15118_202::oer {

// the values of oer_result_t (oer.h), checked in oer_detail.hpp
enum class Result : int {
    ok = 0,
    truncated = 1, // decode: input ends before the encoding does
    invalid = 2,   // decode: malformed encoding
    bound = 3,     // decode: a list is longer than its local bound (no profile)
    space = 4,     // encode: output too large
    value = 5,     // encode: value not allowed by the schema or the local bounds
    absent = 6     // decode: the requested value was not received (C API only)
};

// stored for ENUMERATED values received in the long form (>= 128, unknown to this edition)
constexpr std::uint8_t enum_unknown = 0xFFu;

inline const char* to_string(Result r) noexcept {
    switch (r) {
    case Result::ok:
        return "ok";
    case Result::truncated:
        return "truncated";
    case Result::invalid:
        return "invalid";
    case Result::bound:
        return "bound";
    case Result::space:
        return "space";
    case Result::value:
        return "value";
    case Result::absent:
        return "absent";
    }
    return "?";
}

} // namespace iso15118_202::oer
