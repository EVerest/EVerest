// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include "API.hpp"
#include <iosfwd>
#include <optional>
#include <string>
#include <string_view>

namespace everest::lib::API::V1_0::types::ev_controller {

std::string serialize(ChargeMode val);
std::string serialize(PaymentOption val);
std::string serialize(DerFlavor val);
std::string serialize(DerControlSource val);
std::string serialize(FaultType val);
std::string serialize(IsoSessionEventKind val);
std::string serialize(CommandAckStatus val);
std::string serialize(BspEventKind val);
std::string serialize(SlacStateKind val);
std::string serialize(PowerFlow val);

std::string serialize(BptParams const& val) noexcept;
std::string serialize(DerNegotiatedFunctions const& val) noexcept;
std::string serialize(DerControl const& val) noexcept;
std::string serialize(CurvePoint const& val) noexcept;
std::string serialize(ChargingCurve const& val) noexcept;
std::string serialize(SetChargingCurrentParams const& val) noexcept;
std::string serialize(BcbToggleParams const& val) noexcept;
std::string serialize(SetPresentValuesParams const& val) noexcept;
std::string serialize(StopSessionParams const& val) noexcept;
std::string serialize(EvInfo const& val) noexcept;
std::string serialize(IsoSessionEvent const& val) noexcept;
std::string serialize(BspEvent const& val) noexcept;
std::string serialize(SlacState const& val) noexcept;
std::string serialize(FaultReport const& val) noexcept;
std::string serialize(CommandAck const& val) noexcept;

std::ostream& operator<<(std::ostream& os, ChargeMode const& val);
std::ostream& operator<<(std::ostream& os, PaymentOption const& val);
std::ostream& operator<<(std::ostream& os, DerFlavor const& val);
std::ostream& operator<<(std::ostream& os, DerControlSource const& val);
std::ostream& operator<<(std::ostream& os, FaultType const& val);
std::ostream& operator<<(std::ostream& os, IsoSessionEventKind const& val);
std::ostream& operator<<(std::ostream& os, CommandAckStatus const& val);
std::ostream& operator<<(std::ostream& os, BspEventKind const& val);
std::ostream& operator<<(std::ostream& os, SlacStateKind const& val);
std::ostream& operator<<(std::ostream& os, PowerFlow const& val);

std::ostream& operator<<(std::ostream& os, BptParams const& val);
std::ostream& operator<<(std::ostream& os, DerNegotiatedFunctions const& val);
std::ostream& operator<<(std::ostream& os, DerControl const& val);
std::ostream& operator<<(std::ostream& os, CurvePoint const& val);
std::ostream& operator<<(std::ostream& os, ChargingCurve const& val);
std::ostream& operator<<(std::ostream& os, SetChargingCurrentParams const& val);
std::ostream& operator<<(std::ostream& os, BcbToggleParams const& val);
std::ostream& operator<<(std::ostream& os, SetPresentValuesParams const& val);
std::ostream& operator<<(std::ostream& os, StopSessionParams const& val);
std::ostream& operator<<(std::ostream& os, EvInfo const& val);
std::ostream& operator<<(std::ostream& os, IsoSessionEvent const& val);
std::ostream& operator<<(std::ostream& os, BspEvent const& val);
std::ostream& operator<<(std::ostream& os, SlacState const& val);
std::ostream& operator<<(std::ostream& os, FaultReport const& val);
std::ostream& operator<<(std::ostream& os, CommandAck const& val);

#include <everest_api_types/utilities/deserialize_templates.inc>

std::string serialize(const CarProfilePatch& value);
std::ostream& operator<<(std::ostream& os, const CarProfilePatch& value);

std::string serialize(const CarSession& value);
std::ostream& operator<<(std::ostream& os, const CarSession& value);

std::string serialize(const BehaviorSet& value);
std::ostream& operator<<(std::ostream& os, const BehaviorSet& value);

std::string serialize(const CarProfile& value);
std::ostream& operator<<(std::ostream& os, const CarProfile& value);

std::string serialize(const Selected& value);
std::ostream& operator<<(std::ostream& os, const Selected& value);

std::string serialize(const StateReport& value);
std::ostream& operator<<(std::ostream& os, const StateReport& value);

std::string serialize(const NoCommonMode& value);
std::ostream& operator<<(std::ostream& os, const NoCommonMode& value);

std::string serialize(const InletLockReport& value);
std::ostream& operator<<(std::ostream& os, const InletLockReport& value);

std::string serialize(const CarProtocol& value);
std::ostream& operator<<(std::ostream& os, const CarProtocol& value);

std::string serialize(const CarService& value);
std::ostream& operator<<(std::ostream& os, const CarService& value);

std::string serialize(const CarPayment& value);
std::ostream& operator<<(std::ostream& os, const CarPayment& value);

std::string serialize(const DerFunction& value);
std::ostream& operator<<(std::ostream& os, const DerFunction& value);

std::string serialize(const BehaviorsPatch& value);
std::ostream& operator<<(std::ostream& os, const BehaviorsPatch& value);

std::string serialize(const ResetCar& value);
std::ostream& operator<<(std::ostream& os, const ResetCar& value);

std::string serialize(const ForceUnlock& value);
std::ostream& operator<<(std::ostream& os, const ForceUnlock& value);

CarProfile merge_patch(const CarProfile& car, const CarProfilePatch& patch);
BehaviorSet merge_patch(const BehaviorSet& behaviors, const BehaviorsPatch& patch);
} // namespace everest::lib::API::V1_0::types::ev_controller
