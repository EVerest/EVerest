// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <optional>
#include <vector>

#include <iso15118/message/common_types.hpp>
#include <iso15118/message_2/common_types.hpp>
#include <iso15118/session/protocol.hpp>

namespace iso15118::ev::config {

using Service = message_20::datatypes::ServiceCategory;
using Payment = message_2::datatypes::PaymentOption;
using TransferMode = message_2::datatypes::EnergyTransferMode;

struct Preferences {
    std::vector<ProtocolId> protocols{ProtocolId::ISO15118_20};
    std::vector<Service> services{Service::DC};
    std::vector<Payment> payment{Payment::ExternalPayment};
    std::vector<TransferMode> transfer_modes{TransferMode::DC_extended};
};

struct Selection {
    ProtocolId protocol;
    Service service;
    Payment payment;
    std::optional<int> ac_phases{};
};

enum class Phase {
    Auth20,
    Discovery20,
    Detail20,
    Discovery2,
    Payment2,
    CertificateProbe
};

enum class Mismatch {
    NoCommonProtocol,
    NoCommonService,
    NoCommonPayment
};

struct SelectionMismatch {
    Mismatch reason;
    std::optional<ProtocolId> negotiated_protocol;
};

} // namespace iso15118::ev::config
