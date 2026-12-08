// bobo-sifli shim (SF-M6 placeholder -> SF-GAPS): the arduino-esp32 WebServer BoBo's LAN file-transfer server
// (CrossPointWebServer, WebDAVHandler) is written against. SF-GAPS compiles the real one: arduino-esp32 4.0.0
// libraries/WebServer (the version BoBo's 4.7" build uses; LGPL-2.1), unchanged in third_party/arduino-esp32-webserver,
// over SiFli's NetworkServer/NetworkClient (shim/gaps).
#pragma once

#include "../../third_party/arduino-esp32-webserver/WebServer.h"
