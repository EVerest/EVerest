// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#ifndef OCPP_WEBSOCKET_TLS_TPM_HPP
#define OCPP_WEBSOCKET_TLS_TPM_HPP

#include <ocpp/common/evse_security.hpp>
#include <ocpp/common/websocket/connection_failure_log.hpp>
#include <ocpp/common/websocket/websocket_base.hpp>

#include <everest/util/async/monitor.hpp>
#include <everest/util/queue/thread_safe_queue.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <queue>
#include <string>

struct ssl_ctx_st;

namespace ocpp {

struct ConnectionData;
struct WebsocketMessage;

/// \brief Experimental libwebsockets TLS connection
class WebsocketLibwebsockets final : public WebsocketBase {
public:
    /// \brief Creates a new Websocket object with the providede \p connection_options
    explicit WebsocketLibwebsockets(const WebsocketConnectionOptions& connection_options,
                                    std::shared_ptr<EvseSecurity> evse_security);

    ~WebsocketLibwebsockets() override;

    void set_connection_options(const WebsocketConnectionOptions& connection_options) override;

    bool start_connecting() override;

    void reconnect(long delay) override;

    void close(const WebsocketCloseReason code, const std::string& reason) override;

    bool send(const std::string& message) override;

    void ping() override;

    /// \brief Indicates if the websocket has a valid connection data and is trying to
    ///        connect/reconnect internally even if for the moment it might not be connected
    /// \return True if the websocket is connected or trying to connect, false otherwise
    bool is_trying_to_connect();

    int process_callback(void* wsi_ptr, int callback_reason, void* user, void* in, size_t len);

private:
    bool is_trying_to_connect_internal();
    void close_internal(const WebsocketCloseReason code, const std::string& reason);

    /// \brief Initializes the connection options, including the security info
    /// \return True if it was successful, false otherwise
    bool initialize_connection_options(std::shared_ptr<ConnectionData>& new_connection_data);

    bool tls_init(struct ssl_ctx_st* ctx, const std::string& path_chain, const std::string& path_key,
                  std::optional<std::string>& password);

    /// \brief Websocket processing thread loop
    void thread_websocket_client_loop(std::shared_ptr<ConnectionData> local_data);

    /// \brief Function to handle received messages. Required since from the received message
    ///        callback we also send messages that must block and wait on the client thread
    void thread_websocket_message_recv_loop(std::shared_ptr<ConnectionData> local_data);

    /// \brief Function to handle the deferred callbacks
    void thread_deferred_callback_queue();

    /// \brief Called when a TLS websocket connection is established, calls the connected callback
    void on_conn_connected(ConnectionData* conn_data);

    /// \brief Called when a TLS websocket connection is closed
    void on_conn_close(ConnectionData* conn_data);

    /// \brief Called when a TLS websocket connection fails to be established
    void on_conn_fail(ConnectionData* conn_data);

    /// \brief Logs why a connection attempt failed, as an error unless the same failure was reported recently
    void report_connection_failure(const std::string& failure);

    /// \brief Logs a step of a connection attempt, as info unless earlier attempts failed already
    void log_connection_progress(const std::string& message);

    /// \brief When the connection can send data
    void on_conn_writable();

    /// \brief Called when a message is received over the TLS websocket, calls the message callback
    void on_conn_message(ConnectionData* conn_data, std::string&& message);

    /// \brief Requests a message write, awakes the websocket loop from 'poll'
    void request_write();

    void poll_message(const std::shared_ptr<WebsocketMessage>& msg);

    /// \brief Add a callback to the queue of callbacks to be executed. All will be executed from a single thread
    void push_deferred_callback(const std::function<void()>& callback);

    // \brief Safely closes the already running connection threads
    void safe_close_threads();

    /// \brief Clears all messages and message queues both incoming and outgoing
    void clear_all_queues(ConnectionData* data);

    /// \brief Stops a pending reconnect started by reconnect()
    void stop_reconnect_timer();

    std::shared_ptr<EvseSecurity> evse_security;

    // Connection related data. Created by the first reconnect(), so that a websocket that is never reconnected
    // externally has no timer thread for it. Guarded by reconnect_mutex.
    std::unique_ptr<everest::lib::timer::Timer> reconnect_timer_tpm;
    std::unique_ptr<std::thread> websocket_thread;
    std::shared_ptr<ConnectionData> conn_data;

    // Queue of outgoing messages, notified when a message is sent or aborted
    everest::lib::util::monitor<std::queue<std::shared_ptr<WebsocketMessage>>> m_send_message_queue;

    std::unique_ptr<std::thread> recv_message_thread;

    std::unique_ptr<std::thread> deferred_callback_thread;
    everest::lib::util::thread_safe_queue<std::function<void()>> m_deferred_callback_queue;

    OcppProtocolVersion connected_ocpp_version;

    everest::lib::util::monitor<ConnectionFailureLog> m_connection_failure_log;
};

} // namespace ocpp
#endif // OCPP_WEBSOCKET_HPP
