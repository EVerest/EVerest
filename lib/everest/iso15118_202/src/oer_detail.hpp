// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// Internal to the library: what the generated <module>_oer.cpp files need to convert between the
// C++ values and the C structs. Not installed, not included by any public header.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "oer.h"
#include "oer.hpp"

namespace iso15118_202::oer::detail {

static_assert(static_cast<int>(Result::ok) == OER_OK, "oer::Result must mirror oer_result_t");
static_assert(static_cast<int>(Result::truncated) == OER_ERR_TRUNCATED, "oer::Result must mirror oer_result_t");
static_assert(static_cast<int>(Result::invalid) == OER_ERR_INVALID, "oer::Result must mirror oer_result_t");
static_assert(static_cast<int>(Result::space) == OER_ERR_SPACE, "oer::Result must mirror oer_result_t");
static_assert(static_cast<int>(Result::value) == OER_ERR_VALUE, "oer::Result must mirror oer_result_t");
static_assert(enum_unknown == OER_ENUM_UNKNOWN, "oer::enum_unknown must mirror OER_ENUM_UNKNOWN");

//
// C views -> values (copies)
//

inline std::string to_string(oer_view_t v) {
    return v.len == 0u ? std::string() : std::string(reinterpret_cast<const char*>(v.ptr), v.len);
}

inline std::vector<std::uint8_t> to_bytes(oer_view_t v) {
    return v.len == 0u ? std::vector<std::uint8_t>() : std::vector<std::uint8_t>(v.ptr, v.ptr + v.len);
}

template <std::size_t N> std::array<std::uint8_t, N> to_array(const std::uint8_t* p) {
    std::array<std::uint8_t, N> a{};
    if (p != nullptr) {
        std::memcpy(a.data(), p, N);
    }
    return a;
}

//
// Values -> C views (reference the value; valid while it lives)
//

inline bool to_view(const std::string& s, oer_view_t& v) {
    if (s.size() > 0xFFFFu) {
        return false;
    }
    v.ptr = reinterpret_cast<const std::uint8_t*>(s.data());
    v.len = static_cast<std::uint16_t>(s.size());
    return true;
}

inline bool to_view(const std::vector<std::uint8_t>& b, oer_view_t& v) {
    if (b.size() > 0xFFFFu) {
        return false;
    }
    v.ptr = b.data();
    v.len = static_cast<std::uint16_t>(b.size());
    return true;
}

// Owns the arrays the lists of a C struct point to, until the struct is encoded.
class Store {
public:
    // n value-initialized elements, valid while the Store lives
    template <class T> T* array(std::size_t n) {
        auto a = std::make_shared<std::vector<T>>(n);
        arrays.push_back(a);
        return a->data();
    }

private:
    std::vector<std::shared_ptr<void>> arrays;
};

// Runs a C encoder with a growing output buffer; `out` gets exactly the encoding, or is cleared.
template <class Encode> Result encode_growing(std::vector<std::uint8_t>& out, Encode encode) {
    for (std::size_t cap = 256u;; cap *= 2u) {
        std::size_t n = 0;
        out.resize(cap);
        const oer_result_t rc = encode(out.data(), cap, &n);
        if (rc == OER_OK) {
            out.resize(n);
            return Result::ok;
        }
        if (rc != OER_ERR_SPACE || cap >= (std::size_t{1} << 20)) {
            out.clear();
            return static_cast<Result>(rc);
        }
    }
}

} // namespace iso15118_202::oer::detail
