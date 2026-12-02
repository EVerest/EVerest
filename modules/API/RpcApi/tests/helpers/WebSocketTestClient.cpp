// SPDX-License-Identifier: Apache-2.0
// Copyright chargebyte GmbH and Contributors to EVerest

#include "WebSocketTestClient.hpp"

#include <nlohmann/json.hpp>

#include "JsonRpcUtils.hpp"

using namespace json_rpc_utils;

WebSocketTestClient::WebSocketTestClient(const std::string& address, int port) :
    m_address(address), m_port(port), m_context(nullptr), m_wsi(nullptr), m_connected(false) {

    struct lws_protocols protocols[] = {{"EVerestRpcApi", callback, 0, 0, 0, NULL, 0}, LWS_PROTOCOL_LIST_TERM};

    struct lws_context_creation_info info;
    memset(&info, 0, sizeof(info));
    info.port = CONTEXT_PORT_NO_LISTEN; /* client */
    info.protocols = protocols;
    info.gid = -1;
    info.uid = -1;
    info.user = this;

    m_context = lws_create_context(&info);
    if (!m_context) {
        throw std::runtime_error("Failed to create WebSocket m_context");
    }

    m_ccinfo.context = m_context;
    m_ccinfo.address = m_address.c_str();
    m_ccinfo.port = m_port;
    m_ccinfo.path = "/";
    m_ccinfo.host = m_ccinfo.address;
    m_ccinfo.origin = m_ccinfo.address;
    m_ccinfo.protocol = "EVerestRpcApi";
}

WebSocketTestClient::~WebSocketTestClient() {
    close();
}

int WebSocketTestClient::callback(struct lws* wsi, enum lws_callback_reasons reason, void* user, void* in, size_t len) {
    WebSocketTestClient* client = static_cast<WebSocketTestClient*>(lws_context_user(lws_get_context(wsi)));

    if (client == nullptr) {
        std::cerr << "Error: WebSocketTestClient instance not found!";
        return -1;
    }

    switch (reason) {
    case LWS_CALLBACK_CLIENT_ESTABLISHED:
        client->set_connected(true);
        break;
    case LWS_CALLBACK_EVENT_WAIT_CANCELLED: {
        std::lock_guard<std::mutex> lock(client->m_cv_mutex);
        if (client->m_wsi && client->m_connected && !client->m_pending_sends.empty()) {
            lws_callback_on_writable(client->m_wsi);
        }
        break;
    }
    case LWS_CALLBACK_CLIENT_WRITEABLE: {
        std::lock_guard<std::mutex> lock(client->m_cv_mutex);
        auto& pending = client->m_pending_sends;
        if (pending.empty()) {
            break;
        }

        auto& buffer = pending.front();
        const auto size = buffer.size() - LWS_PRE;
        const int written = lws_write(wsi, buffer.data() + LWS_PRE, size, LWS_WRITE_TEXT);
        if (written < 0 || static_cast<std::size_t>(written) < size) {
            EVLOG_error << "Failed to send message: requested " << size << " bytes, lws_write returned " << written;
            return -1;
        }
        pending.pop_front();
        if (!pending.empty()) {
            lws_callback_on_writable(wsi);
        }
        break;
    }
    case LWS_CALLBACK_CLIENT_RECEIVE: {
        std::lock_guard<std::mutex> lock(client->m_cv_mutex);
        try {
            client->m_partial_message.append(static_cast<char*>(in), len);
            if (lws_is_final_fragment(wsi) && lws_remaining_packet_payload(wsi) == 0) {
                client->m_received_data = std::move(client->m_partial_message);
                client->m_partial_message.clear();
                client->m_received_messages.push_back(client->m_received_data);
                client->m_cv.notify_all();
            }
        } catch (const std::exception& e) {
            EVLOG_error << "Exception occurred while handling data available: " << e.what();
        }
        break;
    }
    case LWS_CALLBACK_CLIENT_CLOSED:
    case LWS_CALLBACK_CLOSED_CLIENT_HTTP: {
        client->set_connected(false);
        EVLOG_info << "Client closed connection: " << (in ? static_cast<const char*>(in) : "(null)")
                   << " reason: " << reason;
        break;
    }
    case LWS_CALLBACK_CLIENT_CONNECTION_ERROR:
        EVLOG_error << "Client connection error: " << (in ? static_cast<const char*>(in) : "(null)");
        break;
    default:
        break;
    }
    return 0;
}

void WebSocketTestClient::set_connected(bool connected) {
    {
        std::lock_guard<std::mutex> lock(m_cv_mutex);
        m_connected = connected;
        if (!connected) {
            m_pending_sends.clear();
        }
    }
    m_cv.notify_all();
}

bool WebSocketTestClient::connect() {
    if (m_context == nullptr) {
        EVLOG_error << "Error: WebSocket m_context not found!";
        return false;
    }
    stop_lws_service_thread(); // Stop any existing service thread, otherwise the connect will fail
    {
        std::lock_guard<std::mutex> lock(m_cv_mutex);
        m_pending_sends.clear();
    }

    m_wsi = lws_client_connect_via_info(&m_ccinfo);

    if (m_wsi == nullptr) {
        EVLOG_error << "Error while connecting to WebSocket server";
    } else {
        EVLOG_info << "Connecting to WebSocket server...";
        start_lws_service_thread();
    }
    return m_wsi != nullptr;
}

void WebSocketTestClient::start_lws_service_thread() {
    if (m_lws_service_running) {
        return;
    }
    m_lws_service_running = true;
    m_lws_service_thread = std::thread([this]() {
        while (m_lws_service_running) {
            lws_service(m_context, 0);
        }
    });
}

void WebSocketTestClient::stop_lws_service_thread() {
    if (!m_lws_service_running) {
        return;
    }
    m_lws_service_running = false;
    lws_cancel_service(m_context);
    if (m_lws_service_thread.joinable()) {
        m_lws_service_thread.join();
    }
}

bool WebSocketTestClient::is_connected() {
    return m_connected;
}

void WebSocketTestClient::send(const std::string& message) {
    try {
        std::lock_guard<std::mutex> lock(m_cv_mutex);
        if (!m_connected) {
            return;
        }
        auto& buffer = m_pending_sends.emplace_back(LWS_PRE + message.size());
        memcpy(buffer.data() + LWS_PRE, message.data(), message.size());
        lws_cancel_service(m_context);
    } catch (const std::exception& e) {
        EVLOG_error << "Error while sending message: " << e.what();
    }
}

const std::string& WebSocketTestClient::receive() const {
    return m_received_data;
}

void WebSocketTestClient::close() {
    stop_lws_service_thread();
    struct lws_context* context;
    {
        std::lock_guard<std::mutex> lock(m_cv_mutex);
        m_wsi = nullptr;
        m_connected = false;
        m_pending_sends.clear();
        context = m_context;
        m_context = nullptr;
    }
    if (context) {
        lws_context_destroy(context);
    }

    EVLOG_info << "WebSocket client closed";
}

void WebSocketTestClient::send_api_hello_req() {
    nlohmann::json apiHelloReq = create_json_rpc_request("API.Hello", {}, 1);

    send(apiHelloReq.dump());
}
