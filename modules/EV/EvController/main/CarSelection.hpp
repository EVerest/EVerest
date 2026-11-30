// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <algorithm>
#include <everest_api_types/ev_controller/API.hpp>
#include <generated/types/iso15118.hpp>

namespace module {
using CarProfile = everest::lib::API::V1_0::types::ev_controller::CarProfile;
namespace car_api = everest::lib::API::V1_0::types::ev_controller;

inline bool offers_ac(const CarProfile& car) {
    return std::any_of(car.services.begin(), car.services.end(), [&](auto service) {
        return compatible(car_api::CarProtocol::ISO15118_20, service, car.inlet) &&
               compatible(car_api::CarProtocol::ISO15118_20, service, car_api::CarInlet::AC);
    });
}

inline bool offers_dc(const CarProfile& car) {
    return std::any_of(car.services.begin(), car.services.end(), [&](auto service) {
        return compatible(car_api::CarProtocol::ISO15118_20, service, car.inlet) &&
               !compatible(car_api::CarProtocol::ISO15118_20, service, car_api::CarInlet::AC);
    });
}

inline bool offers(const CarProfile& car, car_api::CarProtocol protocol) {
    return std::any_of(car.services.begin(), car.services.end(),
                       [&](auto s) { return compatible(protocol, s, car.inlet); }) &&
           std::find(car.protocols.begin(), car.protocols.end(), protocol) != car.protocols.end();
}

inline ::types::iso15118::EnergyTransferMode transfer_mode(car_api::CarService service, int phases) {
    using S = car_api::CarService;
    using M = ::types::iso15118::EnergyTransferMode;
    switch (service) {
    case S::AC:
        return phases == 3 ? M::AC_three_phase_core : M::AC_single_phase_core;
    case S::DC:
        return M::DC_extended;
    case S::AC_BPT:
        return M::AC_BPT;
    case S::DC_BPT:
        return M::DC_BPT;
    case S::MCS:
        return M::MCS;
    case S::MCS_BPT:
        return M::MCS_BPT;
    case S::AC_DER_IEC:
        return M::AC_DER_IEC;
    case S::AC_DER_SAE:
        return M::AC_DER_SAE;
    }
    throw std::invalid_argument("unknown car service");
}
} // namespace module
