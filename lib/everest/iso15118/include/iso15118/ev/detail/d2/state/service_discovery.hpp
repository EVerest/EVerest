// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <cstdint>

#include <iso15118/message_2/service_discovery.hpp>

namespace iso15118::ev::d2::state {

namespace dt = message_2::datatypes;

namespace service_discovery {

// service_scope/service_category omitted: request all offered services.
message_2::ServiceDiscoveryRequest create_request();

} // namespace service_discovery

} // namespace iso15118::ev::d2::state
