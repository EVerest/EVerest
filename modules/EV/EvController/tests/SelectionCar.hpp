// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include "../main/CarSelection.hpp"

namespace module::test {
inline void configure_mode(CarProfile& car, car_api::ChargeMode mode) {
    using P = car_api::CarProtocol;
    using S = car_api::CarService;
    using M = car_api::ChargeMode;
    car.inlet = car_api::CarInlet::Combo;
    switch (mode) {
    case M::AcIec:
        car.protocols = {P::IEC61851};
        car.services = {S::AC};
        break;
    case M::AcIso2:
        car.protocols = {P::ISO15118_2};
        car.services = {S::AC};
        break;
    case M::DcIso2:
        car.protocols = {P::ISO15118_2, P::DIN70121};
        car.services = {S::DC};
        break;
    case M::AcIsoD20:
        car.protocols = {P::ISO15118_20, P::ISO15118_2};
        car.services = {S::AC};
        break;
    case M::DcIsoD20:
        car.protocols = {P::ISO15118_20, P::ISO15118_2, P::DIN70121};
        car.services = {S::DC};
        break;
    case M::AcIsoD20DerIec:
        car.protocols = {P::ISO15118_20};
        car.services = {S::AC_DER_IEC};
        break;
    case M::AcIsoD20DerSae:
        car.protocols = {P::ISO15118_20};
        car.services = {S::AC_DER_SAE};
        break;
    }
}

inline CarProfile start_of(car_api::ChargeMode mode) {
    CarProfile car;
    configure_mode(car, mode);
    car.payment = {car_api::CarPayment::EIM};
    car.ac.phases = 3;
    car.ac.nominal_voltage = 230;
    car.ac.voltage_min = 207;
    car.ac.voltage_max = 253;
    car.ac.max_current_a = 16;
    car.ac.min_current_a = 6;
    car.session.departure_time_s = 3600;
    car.session.e_amount_wh = 25500;
    return car;
}
} // namespace module::test
