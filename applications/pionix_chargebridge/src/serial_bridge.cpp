// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "everest/io/serial/event_pty.hpp"
#include <algorithm>
#include <cerrno>
#include <charge_bridge/bridge_failure.hpp>
#include <charge_bridge/serial_bridge.hpp>
#include <charge_bridge/utilities/logging.hpp>
#include <chrono>
#include <cstring>
#include <everest/io/event/fd_event_handler.hpp>
#include <everest/io/socket/socket.hpp>
#include <protocol/cb_can_message.h>
#include <system_error>

namespace {
const int default_udp_timeout_ms = 1000;
// Liveness comes from the heartbeat session: it closes and reopens this connection when the
// ChargeBridge is lost and found. The kernel keepalive below only covers an idle connection. No
// TCP_USER_TIMEOUT: with pty backpressure the tx path runs against the MCU's 2 KB window by design,
// and Linux counts a window that never admits the whole head of the write queue as no progress,
// so a user timeout aborts a live connection at the slow baud rates after exactly its duration.
const std::uint32_t tcp_keepalive_count = 4;
const std::uint32_t tcp_keepalive_idle_s = 10;
const std::uint32_t tcp_keepalive_interval_s = 2;
// Pause reading the pty once this many payloads wait in the TCP tx buffer, resume on drain. Well
// below max_buffered_tx_payloads (1024), large enough that the MCU never starves.
const std::size_t pty_pause_watermark = 64;
// The MCU advertises a 512 B window and takes one packet per UART transfer: coalesce to the
// window and disable Nagle, otherwise ~200 ms delayed ACK per mini segment (~1-3 kB/s).
const std::size_t serial_tcp_payload_max = 512;
// Delay before a lost connection is re-established. The MCU drops its management link after 2 s
// without a heartbeat and closes the UART TCP connection right after every accept while it is down;
// the host declares the connection lost only after heartbeat.connection_to_s. In between, an
// immediate reconnect would be reset again at once, in a loop.
constexpr auto tcp_reconnect_delay = std::chrono::seconds(1);

// A pty that cannot be opened, e.g. because the group for its slave does not exist yet, or cannot
// be linked is not retried on every loop iteration.
constexpr auto pty_retry_delay = std::chrono::seconds(1);
// Opening a pty looks up the owner and group of its slave, which blocks the event loop for as long
// as the name service takes to fail. The delay between failed opens doubles up to this.
constexpr auto pty_reopen_delay_max = std::chrono::seconds(60);

// The kernel refuses to change owner, group or mode; EINVAL is an id without a mapping in the
// caller's user namespace. Retrying in this process cannot help. A name service that fails with one
// of these is reported as EAGAIN by libio and retried.
bool access_refused(int error) {
    return error == EPERM or error == EACCES or error == EROFS or error == EINVAL;
}

// The open of the current pty failed because the kernel refused the access of its slave.
bool slave_access_refused(everest::lib::io::serial::event_pty& pty) {
    auto const& handler = pty.get_raw_handler();
    return handler and not handler->get_error_string().empty() and access_refused(handler->get_error());
}
} // namespace

namespace charge_bridge {

serial_bridge::serial_bridge(serial_bridge_config const& config, everest::lib::io::event::event_fd& ready_notify) :
    m_pty(config.pty_access),
    m_serial_device(config.serial_device),
    m_tcp_port(config.cb_port),
    m_tcp_remote(config.cb_remote),
    m_ready_notify(ready_notify) {
    using namespace std::chrono_literals;

    if (m_pty.get_slave_path().empty()) {
        auto const& pty = m_pty.get_raw_handler();
        auto const error = pty ? pty->get_error() : EIO;
        auto const access_error = pty ? pty->get_error_string() : std::string{};
        auto const message =
            "Failed to open the pty for " + m_serial_device + ": " +
            (access_error.empty() ? std::error_code(error, std::generic_category()).message() : access_error);
        if (slave_access_refused(m_pty)) {
            throw permanent_bridge_failure(message);
        }
        throw std::runtime_error(message);
    }
    if (not link_pty()) {
        throw std::runtime_error("Failed to setup symbolic links for serial ports");
    }

    m_identifier = config.cb + "/" + config.item;

    m_ready.setCallback([this](auto&, auto&) { m_ready_notify.notify(); });
    m_reconnect_timer.set_single_shot(true);
    m_pty_retry_timer.set_single_shot(true);

    // The MCU accepts a UART TCP connection only while its management link is up, i.e. while it
    // receives heartbeats; otherwise it closes the connection right after the accept. Connecting is
    // therefore gated on the heartbeat-verified connection state, and a lost connection is only
    // re-established once that state is back.
    m_cb_is_connected.setCallback([this](bool last, bool current) {
        if (not last and current) {
            if (m_tcp) {
                if (not m_tcp_ready) {
                    m_reconnect_timer.disarm();
                    m_tcp->reset();
                }
            } else {
                ensure_tcp_client();
            }
        }
        handle_ready();
    });

    m_pty.set_error_handler([this](auto id, auto const& msg) {
        auto const open_failed = id != 0 and m_pty.get_slave_path().empty();
        // Not retried, as a permanent_bridge_failure at startup is not.
        auto const disabled = open_failed and slave_access_refused(m_pty);
        if (disabled or m_pty_last_error_id not_eq id) {
            utilities::print_error(m_identifier, "SERIAL/PTY", id)
                << msg << (disabled ? ", serial bridge permanently disabled" : "") << std::endl;
            m_pty_last_error_id = id;
        }
        m_pty_ready = id == 0;
        if (m_pty_ready) {
            m_pty_reopen_delay = pty_retry_delay;
        } else {
            // The reset opens another pty. Nobody may reach the retired one, or whatever reuses its
            // number, through the link.
            m_symlink.del_link();
            m_pty_linked = false;
            if (disabled) {
                m_pty_retry_timer.disarm();
            } else if (open_failed) {
                m_pty_retry_timer.set_timeout(m_pty_reopen_delay);
                m_pty_reopen_delay = std::min(m_pty_reopen_delay * 2, pty_reopen_delay_max);
            } else {
                m_pty.reset();
            }
        }
        handle_ready();
    });

    m_pty.set_on_ready_action([this]() {
        link_current_pty();
        handle_ready();
    });

    // No backpressure towards the TCP peer, RS-485 semantics: a slave that does not read loses
    // bytes. They queue in the pty and then in the client's tx buffer (max_buffered_tx_payloads);
    // beyond that tx() rejects and the data is dropped without a log line.
    m_pty.set_data_handler([this](auto const& data, auto&) {
        if (not m_tcp) {
            return;
        }
        auto accepted = m_tcp->tx_coalescing(data, serial_tcp_payload_max);
        if (not accepted and not m_tcp_tx_rejected) {
            utilities::print_error(m_identifier, "SERIAL/TCP", -1) << "Dropped serial data, tx rejected" << std::endl;
        }
        m_tcp_tx_rejected = not accepted;
        // Past the watermark stop reading the pty until the buffer drained; a rejected tx pauses too.
        // The on_ready action resumes.
        if (not m_pty_paused and (not accepted or m_tcp->tx_queue_depth() >= pty_pause_watermark)) {
            m_pty_paused = m_pty.pause_rx();
        }
    });
}

void serial_bridge::create_tcp_client(std::string const& remote, uint16_t remote_port) {
    // Dedup latch is per client instance.
    m_tcp_tx_rejected = false;
    m_tcp_last_error_id = -1;
    m_tcp = std::make_unique<everest::lib::io::tcp::tcp_client>(remote, remote_port, default_udp_timeout_ms);
    m_tcp->set_on_ready_action([this]() {
        m_tcp->get_raw_handler()->set_keep_alive(tcp_keepalive_count, tcp_keepalive_idle_s, tcp_keepalive_interval_s);
        try {
            everest::lib::io::socket::enable_tcp_no_delay(m_tcp->get_raw_handler()->get_fd());
        } catch (std::exception const& e) {
            utilities::print_error(m_identifier, "SERIAL/TCP", -1) << e.what() << std::endl;
        }
        // Up edge: resume a pty paused against the previous connection; reset() does not drain.
        resume_pty();
    });
    m_tcp->set_tx_drained_action([this]() { resume_pty(); });
    m_tcp->set_rx_handler([this](auto const& data, auto&) { m_pty.tx(data); });
    m_tcp->set_error_handler([this](auto id, auto const& msg) {
        if (m_tcp_last_error_id not_eq id) {
            utilities::print_error(m_identifier, "SERIAL/TCP", id) << msg << std::endl;
            m_tcp_last_error_id = id;
        }
        m_tcp_ready = id == 0;
        if (not m_tcp_ready) {
            // Without the management link the MCU closes every accepted connection again, so the
            // reconnect waits for the up edge of m_cb_is_connected.
            if (m_tcp and m_cb_is_connected) {
                m_reconnect_timer.set_timeout(tcp_reconnect_delay);
            }
            // Stay paused across the outage: nothing is lost while the slave writer blocks; on_ready
            // resumes.
        }
        handle_ready();
    });
}

void serial_bridge::ensure_tcp_client() {
    if (m_tcp or not m_endpoint_requested or not m_cb_is_connected) {
        return;
    }
    create_tcp_client(m_tcp_remote, m_tcp_port);
    if (m_handler and not m_handler->register_event_handler(m_tcp.get())) {
        utilities::print_error(m_identifier, "SERIAL/TCP", -1) << "Failed to register TCP client" << std::endl;
        m_handler->unregister_event_handler(m_tcp.get());
        drop_tcp_client();
    }
}

void serial_bridge::handle_reconnect_timer() {
    if (m_tcp and not m_tcp_ready and m_cb_is_connected) {
        m_tcp->reset();
    }
}

void serial_bridge::drop_tcp_client() {
    m_reconnect_timer.disarm();
    m_tcp_ready = false;
    m_tcp_last_error_id = -1;
    if (m_tcp) {
        if (m_handler) {
            m_handler->unregister_event_handler(m_tcp.get());
        }
        m_tcp->reset();
    }
    m_tcp.reset();
    // No TCP client left to drain the buffer that caused a pause.
    resume_pty();
}

bool serial_bridge::link_pty() {
    // The pty already has its configured owner, group and mode, so whoever waits for the link opens
    // it with its final permissions.
    m_pty_linked = m_symlink.set_link(m_pty.get_slave_path(), m_serial_device);
    return m_pty_linked;
}

void serial_bridge::link_current_pty() {
    if (m_pty_linked) {
        return;
    }
    if (link_pty()) {
        m_pty_link_failure_reported = false;
        return;
    }
    auto const error = errno;
    if (not m_pty_link_failure_reported) {
        utilities::print_error(m_identifier, "SERIAL/PTY", error)
            << "Failed to link " << m_serial_device
            << " to the pty: " << std::error_code(error, std::generic_category()).message() << std::endl;
        m_pty_link_failure_reported = true;
    }
    m_pty_retry_timer.set_timeout(pty_retry_delay);
}

void serial_bridge::handle_pty_retry_timer() {
    if (m_pty.get_slave_path().empty()) {
        m_pty.reset();
        return;
    }
    // A pty that reported an error is retired; its replacement is linked from the ready action.
    if (m_pty_ready) {
        link_current_pty();
        handle_ready();
    }
}

void serial_bridge::resume_pty() {
    if (m_pty_paused) {
        m_pty.resume_rx();
        m_pty_paused = false;
    }
}

void serial_bridge::disconnect_cb_endpoint() {
    m_endpoint_requested = false;
    drop_tcp_client();
    handle_ready();
}

void serial_bridge::connect_cb_endpoint(std::string const& remote) {
    m_tcp_remote = remote;
    drop_tcp_client();
    m_endpoint_requested = true;
    ensure_tcp_client();
    handle_ready();
}

void serial_bridge::set_cb_connection_status(bool connected) {
    m_cb_is_connected.set(connected);
}

std::string serial_bridge::get_slave_path() {
    return m_pty.get_slave_path();
}

bool serial_bridge::register_events(everest::lib::io::event::fd_event_handler& handler) {
    m_handler = &handler;
    auto result = handler.register_event_handler(&m_pty);
    result = handler.register_event_handler(&m_reconnect_timer, [this](auto&) { handle_reconnect_timer(); }) && result;
    result = handler.register_event_handler(&m_pty_retry_timer, [this](auto&) { handle_pty_retry_timer(); }) && result;
    if (m_tcp) {
        result = handler.register_event_handler(m_tcp.get()) && result;
    }
    return result;
}

bool serial_bridge::unregister_events(everest::lib::io::event::fd_event_handler& handler) {
    auto result = handler.unregister_event_handler(&m_pty);
    result = handler.unregister_event_handler(&m_reconnect_timer) && result;
    result = handler.unregister_event_handler(&m_pty_retry_timer) && result;
    if (m_tcp) {
        result = handler.unregister_event_handler(m_tcp.get()) && result;
    }
    m_handler = nullptr;
    return result;
}

void serial_bridge::handle_ready() {
    m_ready.set(m_tcp_ready and m_pty_ready and m_pty_linked and m_cb_is_connected);
}

bool serial_bridge::available() const {
    return m_ready;
}

} // namespace charge_bridge
