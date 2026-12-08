// bobo-sifli SF-GAPS: how links2004's arduinoWebSockets 2.7.3 (third_party/arduinoWebSockets, the version BoBo's
// platformio lib_deps pins; LGPL-2.1, compiled unchanged) is built on SiFli. It is compiled as on BoBo's ESP32
// builds - the library's ESP32 platform block (15 KiB frames, WEBSOCKETS_USE_BIG_MEM, yield()) and its NETWORK_ESP32
// transport (WiFiServer/WiFiClient, accept loop on hasClient()) - over SiFli's arduino-esp32-style NetworkServer /
// NetworkClient (shim/gaps): `ESP32` is defined and WiFiClient/WiFiServer name those two types, for the library's
// own sources (websockets_sifli_tu.h, forced) and around its header where BoBo includes it (shim/m6/
// WebSocketsServer.h, push/pop), so every translation unit sees the same class layout. SF-NET's WiFiClient (outbound
// HTTP/TLS) is untouched outside that scope. The two ESP32-only calls the library makes are answered here:
// esp_sha(SHA1) for the handshake key (sha/sha_parallel_engine.h -> BoBo's SHA-1) and the RNG register for its
// random seed (soc/wdev_reg.h -> esp_random()).
#pragma once

#include <Arduino.h>
#include <esp_idf_version.h>

#include "NetworkClient.h"
#include "NetworkServer.h"
#include "pgmspace.h"

#ifndef ESP_ARDUINO_VERSION_VAL
#define ESP_ARDUINO_VERSION_VAL(major, minor, patch) (((major) << 16) | ((minor) << 8) | (patch))
#endif
#ifndef ESP_ARDUINO_VERSION
#define ESP_ARDUINO_VERSION ESP_ARDUINO_VERSION_VAL(4, 0, 0)  // the arduino-esp32 BoBo's 4.7" build uses
#endif
#ifndef CORE_HAS_LIBB64
#define CORE_HAS_LIBB64 1  // arduino-esp32 core's libb64 (third_party/arduino-esp32-libb64), as on ESP32
#endif
