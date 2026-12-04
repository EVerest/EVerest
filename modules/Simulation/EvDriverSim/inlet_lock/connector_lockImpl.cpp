// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "connector_lockImpl.hpp"

namespace module {
namespace inlet_lock {

void connector_lockImpl::init() {
}

void connector_lockImpl::ready() {
}

void connector_lockImpl::shutdown() {
}

void connector_lockImpl::handle_lock() {
    mod->actuate_inlet(true);
}

void connector_lockImpl::handle_unlock() {
    mod->actuate_inlet(false);
}

} // namespace inlet_lock
} // namespace module
