
target_sources(ocpp
    PRIVATE
        connection_failure_log.cpp
        websocket_base.cpp
        websocket_uri.cpp
        websocket.cpp
        tls_curves.cpp
        tls_policy.cpp
        websocket_libwebsockets.cpp
)
