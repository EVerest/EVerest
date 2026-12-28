// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
//
// Lists that are filled to the maximum of the schema, pinned against an independent EXI codec.
//
// EXI 1.0 section 8.5.4.1.6 expands a particle e{n,m} into m terms. After the m-th element only the
// end of the list can follow, and its event code takes one bit instead of two. A codec that has this
// wrong still reads its own output, so the expected streams come from Exificient.

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>
#include <vector>

#include <cbv2g/common/exi_bitstream.h>
#include <cbv2g/iso_2/iso2_msgDefDatatypes.h>
#include <cbv2g/iso_2/iso2_msgDefDecoder.h>
#include <cbv2g/iso_2/iso2_msgDefEncoder.h>

namespace {

struct Vector {
    const char* name;
    int energy_transfer_modes;
    int services;
    std::vector<uint8_t> stream;
};

// ServiceDiscoveryRes, SessionID 0102030405060708, PaymentOptions Contract and ExternalPayment
const std::vector<Vector> VECTORS = {
    {"5 of 6 energy transfer modes", 5, 2, {0x80, 0x98, 0x02, 0x00, 0x40, 0x80, 0xc1, 0x01, 0x41, 0x81,
                                            0xc2, 0x11, 0xc0, 0x00, 0x08, 0x00, 0x48, 0x28, 0x00, 0x20,
                                            0x81, 0x84, 0x20, 0x01, 0x92, 0x50, 0x01, 0x09, 0x28, 0x80}},
    {"6 of 6 energy transfer modes", 6, 2, {0x80, 0x98, 0x02, 0x00, 0x40, 0x80, 0xc1, 0x01, 0x41, 0x81, 0xc2,
                                            0x11, 0xc0, 0x00, 0x08, 0x00, 0x48, 0x28, 0x00, 0x20, 0x81, 0x84,
                                            0x0a, 0x00, 0x06, 0x49, 0x40, 0x04, 0x24, 0xa2, 0x00}},
};

} // namespace

TEST_CASE("ISO 15118-2 ServiceDiscoveryRes with a full list of energy transfer modes", "[cbv2g][iso2]") {
    for (const auto& vector : VECTORS) {
        DYNAMIC_SECTION(vector.name) {
            auto input = vector.stream;
            exi_bitstream_t stream;
            exi_bitstream_init(&stream, input.data(), input.size(), 0, nullptr);

            static struct iso2_exiDocument document;
            REQUIRE(decode_iso2_exiDocument(&stream, &document) == 0);
            CHECK(exi_bitstream_get_length(&stream) == input.size());

            const auto& response = document.V2G_Message.Body.ServiceDiscoveryRes;
            const auto& modes = response.ChargeService.SupportedEnergyTransferMode.EnergyTransferMode;
            REQUIRE(modes.arrayLen == vector.energy_transfer_modes);
            for (int i = 0; i < modes.arrayLen; ++i) {
                CHECK(static_cast<int>(modes.array[i]) == i);
            }
            // what follows the list is only read correctly if the end of the list was
            REQUIRE(response.ServiceList_isUsed);
            CHECK(response.ServiceList.Service.arrayLen == vector.services);
            CHECK(response.ServiceList.Service.array[0].ServiceID == 3);

            std::vector<uint8_t> output(256);
            exi_bitstream_init(&stream, output.data(), output.size(), 0, nullptr);
            REQUIRE(encode_iso2_exiDocument(&stream, &document) == 0);
            output.resize(exi_bitstream_get_length(&stream));
            CHECK(output == vector.stream);
        }
    }
}
