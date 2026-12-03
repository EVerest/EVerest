// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
// The C API used from C++: every C header must have extern "C" so that C++ callers, including the
// static inline in-place accessors, link against the C objects.
#include <cstdint>
#include <cstdio>

#include "esdp_oer.h"

int main() {
    esdp_charging_interface_extension_t value{};
    value.charging_interface = ESDP_CHARGING_INTERFACE_IEC_62196_3_FF;
    value.interface_type = ESDP_INTERFACE_TYPE_CONNECTOR_PLUG;
    std::uint8_t buf[64];
    std::size_t n = 0;
    esdp_encoder_t enc; // one at a time
    (void)esdp_encode_begin(&enc, buf, sizeof(buf));
    (void)esdp_encode_charging_interface(&enc, &value);
    if (esdp_encode_end(&enc, &n) != OER_OK) {
        return 1;
    }
    esdp_msg_t m;
    if (esdp_scan(buf, n, &m) != OER_OK) {
        return 1;
    }
    esdp_charging_interface_extension_t ci; // extract
    if (esdp_extract_charging_interface(&m, &ci) != OER_OK) {
        return 1;
    }
    esdp_charging_interface_extension_ref_t ref = esdp_msg_charging_interface(&m); // in place
    const int v = ci.charging_interface;
    const int v_inplace = esdp_charging_interface_charging_interface(&ref);

    const bool ok = v == ESDP_CHARGING_INTERFACE_IEC_62196_3_FF && v_inplace == v;
    std::printf("C API from C++ (scan, extract, inplace): %s\n", ok ? "ok" : "FAILED");
    return ok ? 0 : 1;
}
