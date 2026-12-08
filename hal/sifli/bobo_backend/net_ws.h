// bobo-sifli SF-NET (step 8): SiFli backend = the ESP32 backend of port/step8-net 68b17bcc (copied; differences marked
// 'SiFli:'). It can be the same because SiFli compiles the same objects under the same names: src/NetworkStartup.cpp
// unchanged, Arduino's WiFi/WiFiClient (app/net/wifi_sifli.cpp, wifi_client_sifli.cpp), SecureNet's SecureClient
// (app/net/tls_sifli.cpp) with its header-only HTTP, mcp::http* (app/net/https_sifli.cpp).
// bobo-hal ESP32 backend for <bobo/net_ws.h>: WsClient is the firmware's voice::WsClient (src/ai/WsClient,
// esp_transport_ssl), unchanged. Included at the end of <bobo/net_ws.h>; firmware sources only.
#pragma once

#include <ai/WsClient.h>

#include <type_traits>

namespace bobo::net {
using WsClient = ::voice::WsClient;
}  // namespace bobo::net

static_assert(std::is_same_v<bobo::net::WsClient, voice::WsClient>, "WsClient is voice::WsClient");
