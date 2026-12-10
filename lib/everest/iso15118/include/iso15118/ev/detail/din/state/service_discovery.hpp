// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <cstdint>

#include <iso15118/message_din/service_discovery.hpp>

namespace iso15118::ev::din::state {

namespace dt = message_din::datatypes;

namespace service_discovery {

message_din::ServiceDiscoveryRequest create_request();

} // namespace service_discovery

} // namespace iso15118::ev::din::state
