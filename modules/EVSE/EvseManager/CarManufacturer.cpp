// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "CarManufacturer.hpp"
#include <set>

namespace module {

types::evse_manager::CarManufacturer get_manufacturer_from_mac(const std::string& mac) {
    // Tesla MA-Ls (OUIs) according to http://standards-oui.ieee.org/oui.txt
    const std::set<std::string> tesla = {
        "0C:29:8F", "4C:FC:AA", "54:F8:F0", "90:E6:43", "98:ED:5C", "D4:4F:14",
    };

    if (mac.size() < 8) {
        return types::evse_manager::CarManufacturer::Unknown;
    }

    if (mac.substr(0, 8) == "00:7D:FA") {
        return types::evse_manager::CarManufacturer::VolkswagenGroup;
    }

    if (tesla.count(mac.substr(0, 8)) > 0) {
        return types::evse_manager::CarManufacturer::Tesla;
    }

    // Tesla also acquired a /28 sub-range, let's have a dedicated check for this
    // https://maclookup.app/vendors/tesla-inc
    if (mac.substr(0, 10) == "DC:44:27:1") {
        return types::evse_manager::CarManufacturer::Tesla;
    }

    return types::evse_manager::CarManufacturer::Unknown;
}

} // namespace module
