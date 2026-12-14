// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// Test driver for the generic module, C++ value types (test_generic.py): same line protocol as
// driver.c. "x" lines encode a Message whose item has more flags than SIZE (1..4) allows (must give value).
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

#include "gen_oer.hpp"

namespace gen = iso15118_202::gen;
namespace oer = iso15118_202::oer;

namespace {

std::vector<std::uint8_t> from_hex(const std::string& s) {
    std::vector<std::uint8_t> out;
    for (std::size_t i = 0; i + 1 < s.size(); i += 2) {
        out.push_back(static_cast<std::uint8_t>(std::stoul(s.substr(i, 2), nullptr, 16)));
    }
    return out;
}

void print_result(oer::Result rc, const std::vector<std::uint8_t>& buf) {
    std::printf("%d ", static_cast<int>(rc));
    if (rc != oer::Result::ok) {
        std::printf("-");
    }
    for (std::size_t i = 0; rc == oer::Result::ok && i < buf.size(); i++) {
        std::printf("%02x", buf[i]);
    }
    std::printf("\n");
    std::fflush(stdout);
}

template <typename T> void round_trip(const std::vector<std::uint8_t>& in) {
    T v;
    std::vector<std::uint8_t> out;
    oer::Result rc = gen::decode(in.data(), in.size(), v);
    if (rc == oer::Result::ok) {
        rc = gen::encode(v, out);
    }
    print_result(rc, out);
}

} // namespace

int main() {
    std::string line;
    while (std::getline(std::cin, line)) {
        const auto in = from_hex(line.size() > 2 ? line.substr(2) : std::string());
        if (line[0] == 'm') {
            round_trip<gen::Message>(in);
        } else if (line[0] == 's') {
            round_trip<gen::Status>(in);
        } else {
            gen::Message m;
            m.items.resize(1);
            m.items[0].flags = std::vector<gen::Kind>(5, gen::Kind::red);
            std::vector<std::uint8_t> out;
            print_result(gen::encode(m, out), out);
        }
    }
    return 0;
}
