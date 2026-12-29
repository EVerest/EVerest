// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <ocpp/common/charging_station_base.hpp>

namespace ocpp {
ChargingStationBase::ChargingStationBase(const std::shared_ptr<EvseSecurity>& evse_security,
                                         const std::optional<SecurityConfiguration>& security_configuration) :
    timer_thread(std::make_unique<everest::lib::timer::TimerThread>()) {

    if (evse_security != nullptr) {
        this->evse_security = evse_security;
    } else {
        if (!security_configuration.has_value()) {
            throw std::runtime_error("No implementation of EvseSecurity interface and no SecurityConfiguration "
                                     "provided to chargepoint constructor. One of options must be set");
        }
        this->evse_security = std::make_shared<EvseSecurityImpl>(security_configuration.value());
    }
}

ChargingStationBase::~ChargingStationBase() = default;

} // namespace ocpp
