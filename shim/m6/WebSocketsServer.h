// bobo-sifli shim (SF-M6 placeholder -> SF-GAPS): links2004's WebSocketsServer, which BoBo's LAN file-transfer server
// uses for fast uploads (CrossPointWebServer: port 81). SF-GAPS compiles the real one, arduinoWebSockets 2.7.3
// unchanged (third_party/arduinoWebSockets). Its header is included the way the library's own sources are compiled
// (shim/gaps/websockets_sifli.h, websockets_sifli_tu.h): the ESP32 platform/transport branch over NetworkClient /
// NetworkServer - scoped with push/pop so nothing outside the library's declarations sees ESP32 or the renamed
// WiFiClient/WiFiServer.
//
// One addition, not a change: the library's class is compiled as WebSocketsServerLibrary and BoBo gets
// WebSocketsServer = that class plus a sendTXT(uint8_t, String&&) forwarder. Arduino's String concatenation yields an
// lvalue (StringSumHelper&) that binds to the library's sendTXT(uint8_t, String&); the SiFli String shim
// (shim/arduino/WString.h) returns a value, so BoBo's sendTXT(num, "ERROR:File already exists: " + name)
// (CrossPointWebServer.cpp) needs the rvalue overload to compile unchanged. Same bytes go out.
#pragma once

#include "../gaps/websockets_sifli.h"

#pragma push_macro("ESP32")
#pragma push_macro("WiFiClient")
#pragma push_macro("WiFiServer")
#pragma push_macro("WebSocketsServer")
#undef ESP32
#define ESP32 1
#define WiFiClient NetworkClient
#define WiFiServer NetworkServer
#define WebSocketsServer WebSocketsServerLibrary
#include "../../third_party/arduinoWebSockets/WebSocketsServer.h"
#pragma pop_macro("WebSocketsServer")
#pragma pop_macro("WiFiServer")
#pragma pop_macro("WiFiClient")
#pragma pop_macro("ESP32")

class WebSocketsServer : public WebSocketsServerLibrary {
 public:
  using WebSocketsServerLibrary::WebSocketsServerLibrary;
  using WebSocketsServerLibrary::sendTXT;
  bool sendTXT(uint8_t num, String&& payload) { return WebSocketsServerLibrary::sendTXT(num, payload); }
};
