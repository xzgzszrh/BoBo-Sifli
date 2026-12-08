// bobo-sifli SF-NET (step 8): SiFli backend = the ESP32 backend of port/step8-net 68b17bcc (copied; differences marked
// 'SiFli:'). It can be the same because SiFli compiles the same objects under the same names: src/NetworkStartup.cpp
// unchanged, Arduino's WiFi/WiFiClient (app/net/wifi_sifli.cpp, wifi_client_sifli.cpp), SecureNet's SecureClient
// (app/net/tls_sifli.cpp) with its header-only HTTP, mcp::http* (app/net/https_sifli.cpp).
// bobo-hal ESP32 backend: <bobo/net.h> types are NetworkStartup's own (src/NetworkStartup.h): Lease IS
// NetworkStartup::WifiLease, Transfer / JobSlot / Exclusive / ConnectResult the classes and enum of the same
// name. Nothing is wrapped, so a converted declaration is the object it was. src/NetworkStartup.h is reached
// through the firmware's include path (src/), so only firmware sources include <bobo/net.h>.
#pragma once

#include <NetworkStartup.h>

namespace bobo::net {

using ConnectResult = ::NetworkStartup::ConnectResult;
using Lease = ::NetworkStartup::WifiLease;
using Transfer = ::NetworkStartup::Transfer;
using JobSlot = ::NetworkStartup::JobSlot;
using Exclusive = ::NetworkStartup::Exclusive;

}  // namespace bobo::net
