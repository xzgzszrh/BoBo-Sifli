// bobo-sifli SF-NET (step 8): SiFli backend = the ESP32 backend of port/step8-net 68b17bcc (copied; differences marked
// 'SiFli:'). It can be the same because SiFli compiles the same objects under the same names: src/NetworkStartup.cpp
// unchanged, Arduino's WiFi/WiFiClient (app/net/wifi_sifli.cpp, wifi_client_sifli.cpp), SecureNet's SecureClient
// (app/net/tls_sifli.cpp) with its header-only HTTP, mcp::http* (app/net/https_sifli.cpp).
// bobo-hal ESP32 backend for <bobo/net.h>: every function is the NetworkStartup call it stands for
// (src/NetworkStartup.cpp: the radio's task, the leases, the linger, the retry backoff, the job slot), always
// inlined, so a converted call site compiles to the call it replaced. Included at the end of <bobo/net.h>.
// The functions are defined here only (the interface documents them; see <bobo/net.h>).
#pragma once

#include <type_traits>

namespace bobo::net {

// SiFli: no 4G module (Cellular.cpp's portable part reports "not selected"); Wi-Fi when the station has its
// address. Bluetooth PAN as a second uplink is not ported yet: Link::BtPan is never reported.
BOBO_INLINE Link active() { return ::WiFi.status() == WL_CONNECTED ? Link::Wifi : Link::None; }
BOBO_INLINE bool online() { return ::NetworkStartup::online(); }
BOBO_INLINE bool radioOn() { return ::NetworkStartup::radioOn(); }
BOBO_INLINE bool busy() { return ::NetworkStartup::busy(); }
BOBO_INLINE uint32_t radioGeneration() { return ::NetworkStartup::radioGeneration(); }
BOBO_INLINE bool userConnecting() { return ::NetworkStartup::userConnecting(); }
BOBO_INLINE bool autoReconnectPaused() { return ::NetworkStartup::autoReconnectPaused(); }
BOBO_INLINE bool backgroundAllowed() { return ::NetworkStartup::backgroundAllowed(); }
BOBO_INLINE bool keepJoinedWanted() { return ::NetworkStartup::keepJoinedWanted(); }

BOBO_INLINE ConnectResult request() { return ::NetworkStartup::initWifi(); }
BOBO_INLINE void noteUserRequest() { ::NetworkStartup::noteUserRequest(); }
BOBO_INLINE bool due(const uint32_t lastMs, const uint32_t intervalMs) {
  return ::NetworkStartup::due(lastMs, intervalMs);
}

BOBO_INLINE bool backgroundHeapOk(const size_t stack) { return ::NetworkStartup::backgroundHeapOk(stack); }
BOBO_INLINE bool tryJob(const size_t stack) { return ::NetworkStartup::tryJob(stack); }
BOBO_INLINE void endJob() { ::NetworkStartup::endJob(); }
BOBO_INLINE void keepWindow() { ::NetworkStartup::keepWindow(); }
BOBO_INLINE bool exclusive() { return ::NetworkStartup::exclusive(); }
BOBO_INLINE void readerBusyFor(const uint32_t ms) { ::NetworkStartup::readerBusyFor(ms); }
BOBO_INLINE void readerDone() { ::NetworkStartup::readerDone(); }
BOBO_INLINE bool readerBusy() { return ::NetworkStartup::readerBusy(); }

BOBO_INLINE void tick() { ::NetworkStartup::tick(); }
BOBO_INLINE void shutdown() { ::NetworkStartup::shutdown(); }
BOBO_INLINE void shutdown(GfxRenderer& renderer) { ::NetworkStartup::shutdown(renderer); }
BOBO_INLINE void halt() { ::NetworkStartup::halt(); }
BOBO_INLINE void radioOffNow() { ::NetworkStartup::radioOffNow(); }
BOBO_INLINE void logStatus() { ::NetworkStartup::logStatus(); }
BOBO_INLINE void prepare(GfxRenderer& renderer) { ::NetworkStartup::prepare(renderer); }

}  // namespace bobo::net

// Compile-time proof that the types are NetworkStartup's own (no code or data is emitted).
static_assert(std::is_same_v<bobo::net::Lease, NetworkStartup::WifiLease>, "Lease is NetworkStartup::WifiLease");
static_assert(std::is_same_v<bobo::net::ConnectResult, NetworkStartup::ConnectResult>, "ConnectResult is NetworkStartup's");
static_assert(!std::is_copy_constructible_v<bobo::net::Lease> && !std::is_copy_constructible_v<bobo::net::Transfer>,
              "leases and transfers are not copyable");
