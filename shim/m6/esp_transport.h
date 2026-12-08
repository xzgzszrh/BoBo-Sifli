// bobo-sifli shim (SF-INT): the part of ESP-IDF's tcp_transport API that src/ai/WsClient.cpp (bobo::net::WsClient,
// the AI voice sessions) uses, so that file compiles unchanged. The SiFli implementation is app/net/ws_transport_sifli.cpp
// on SF-NET's TLS client (freeink::SecureClient over mbedTLS 2.28 + an lwIP socket, app/net/tls_sifli.cpp): the same
// certificate decisions as every other BoBo https connection on SiFli (bundle + host name, TLS 1.2).
// Semantics as ESP-IDF's: connect -> 0 / -1; read -> bytes, 0 on timeout, -1 on error / closed; write -> bytes or -1;
// poll_read -> 1 readable (incl. records mbedTLS already decrypted), 0 timeout, -1 error.
#pragma once

#include <cstddef>

struct esp_transport_item_t;
typedef struct esp_transport_item_t* esp_transport_handle_t;

int esp_transport_connect(esp_transport_handle_t t, const char* host, int port, int timeout_ms);
int esp_transport_read(esp_transport_handle_t t, char* buffer, int len, int timeout_ms);
int esp_transport_write(esp_transport_handle_t t, const char* buffer, int len, int timeout_ms);
int esp_transport_poll_read(esp_transport_handle_t t, int timeout_ms);
int esp_transport_close(esp_transport_handle_t t);
int esp_transport_destroy(esp_transport_handle_t t);
