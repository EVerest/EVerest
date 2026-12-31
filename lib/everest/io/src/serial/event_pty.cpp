// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <cstring>
#include <everest/io/serial/event_pty.hpp>
#include <sys/types.h>
#include <termios.h>
#include <unistd.h>

namespace everest::lib::io::serial {

event_pty::event_pty() = default;

event_pty::event_pty(utilities::file_access const& slave_access) : event_pty_base(slave_access) {
}

void event_pty::set_status_handler(cb_status const& handler) {
    m_status = handler;
}

void event_pty::set_data_handler(cb_rx const& handler) {
    m_data = handler;
    set_rx_handler([this, handler](auto const& pl, auto& obj) {
        if (pl.size() > 0) {
            if (pl[0] == 0) {
                if (m_data) {
                    m_data({pl.begin() + 1, pl.end()}, obj);
                }
            } else {
                if (m_status) {
                    m_status(get_raw_handler()->get_status());
                }
            }
        }
    });
}

std::string event_pty::get_slave_path() {
    auto const& handler = get_raw_handler();
    return handler ? handler->get_slave_path() : std::string{};
}

} // namespace everest::lib::io::serial
