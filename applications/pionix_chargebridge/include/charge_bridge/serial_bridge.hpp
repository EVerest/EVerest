// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <charge_bridge/utilities/symlink.hpp>
#include <chrono>
#include <everest/io/event/fd_event_register_interface.hpp>
#include <everest/io/event/timer_fd.hpp>
#include <everest/io/serial/event_pty.hpp>
#include <everest/io/tcp/tcp_client.hpp>
#include <everest/io/utilities/file_access.hpp>
#include <everest/util/misc/observable.hpp>
#include <memory>

namespace charge_bridge {

struct serial_bridge_config {
    std::string cb;
    std::string item;
    std::uint16_t cb_port;
    std::string cb_remote;
    std::string serial_device;
    everest::lib::io::utilities::file_access pty_access;
};

class serial_bridge : public everest::lib::io::event::fd_event_register_interface {
public:
    serial_bridge(serial_bridge_config const& config, everest::lib::io::event::event_fd& ready_notify);
    ~serial_bridge() = default;

    bool register_events(everest::lib::io::event::fd_event_handler& handler) override;
    bool unregister_events(everest::lib::io::event::fd_event_handler& handler) override;
    void disconnect_cb_endpoint();
    void connect_cb_endpoint(std::string const& remote);
    // Heartbeat-verified connection state. The TCP client connects on the up edge and does not
    // reconnect while it is down.
    void set_cb_connection_status(bool connected);
    std::string get_slave_path();
    bool available() const;

private:
    void create_tcp_client(std::string const& remote, uint16_t remote_port);
    void ensure_tcp_client();
    void drop_tcp_client();
    void handle_reconnect_timer();
    void handle_ready();
    void resume_pty();
    // Points the link at the current pty.
    bool link_pty();
    // link_pty() unless linked; a failure is retried by m_pty_retry_timer.
    void link_current_pty();
    void handle_pty_retry_timer();

    everest::lib::io::serial::event_pty m_pty;
    std::unique_ptr<everest::lib::io::tcp::tcp_client> m_tcp;
    utilities::symlink m_symlink;
    std::string m_serial_device;
    // The link points at the current pty. False from a pty error until its replacement is linked.
    bool m_pty_linked{false};
    std::string m_identifier;
    int m_tcp_last_error_id = -1;
    int m_pty_last_error_id = -1;
    bool m_pty_link_failure_reported{false};
    bool m_tcp_tx_rejected{false};
    bool m_pty_paused{false};
    std::uint16_t m_tcp_port{0};
    std::string m_tcp_remote;
    bool m_tcp_ready{false};
    bool m_pty_ready{false};
    // connect_cb_endpoint() has been called and disconnect_cb_endpoint() has not: the client may
    // be created as soon as the connection state allows it.
    bool m_endpoint_requested{false};
    everest::lib::util::observable<bool> m_cb_is_connected{false};
    everest::lib::io::event::timer_fd m_reconnect_timer;
    // Reopens a pty that could not be opened, links one that could not be linked.
    everest::lib::io::event::timer_fd m_pty_retry_timer;
    // Delay before the next reopen, doubled by every failed one.
    std::chrono::seconds m_pty_reopen_delay{1};
    everest::lib::util::observable<bool> m_ready{false};
    everest::lib::io::event::event_fd& m_ready_notify;
    // Set while registered; a client created later registers itself here.
    everest::lib::io::event::fd_event_handler* m_handler{nullptr};
};

} // namespace charge_bridge
