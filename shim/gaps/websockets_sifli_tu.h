// bobo-sifli SF-GAPS: forced include (-include) of arduinoWebSockets' own sources (WebSockets.cpp,
// WebSocketsServer.cpp) on SiFli - see websockets_sifli.h and shim/m6/WebSocketsServer.h (the same names, so the
// library's definitions and BoBo's view of the class agree). Not for any other file.
#pragma once

#define ESP32 1
#include "websockets_sifli.h"
#define WiFiClient NetworkClient
#define WiFiServer NetworkServer
#define WebSocketsServer WebSocketsServerLibrary
#define randomSeed(seed) ((void)(seed))  // WebSocketsServer::begin(); the library draws nothing on the server side
#ifndef bit
#define bit(b) (1UL << (b))  // Arduino.h's, for the frame header bits (WebSockets.cpp)
#endif
