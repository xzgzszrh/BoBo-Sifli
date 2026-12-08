// bobo-sifli SF-GAPS: the TLS client type arduinoWebSockets' ESP32 transport names (WEBSOCKETS_NETWORK_SSL_CLASS).
// BoBo runs only the WebSocket server (ws://, LAN), which never creates one: an empty NetworkClient subclass keeps the
// library's WSclient_t layout as on ESP32 (an `ssl` pointer) and its clientDisconnect() compiling.
#pragma once

#include "NetworkClient.h"

class WiFiClientSecure : public NetworkClient {};
