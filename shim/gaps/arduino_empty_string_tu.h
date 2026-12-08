// bobo-sifli SF-GAPS: arduino-esp32's WString.h exports a shared `emptyString` (WebServer returns references to it
// from responseHeader()/headerName(); its AuthenticationMiddleware assigns it). The SiFli String shim does not: an
// inline String object in that header would cost every translation unit a guard and an initializer (~1.2 KB of SRAM
// over BoBo's ~300 sources, measured on v1401). So the arduino-esp32 WebServer sources that use it get this
// declaration as a forced include (-include; via webserver_sifli_tu.h for WebServer.cpp) and the one object is
// defined in app/gaps/arduino_compat_sifli.cpp. Not for any other file.
#pragma once

#include "WString.h"

extern const String emptyString;
