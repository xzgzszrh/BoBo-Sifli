// bobo-sifli SF-NET (step 8): SiFli backend = the ESP32 backend of port/step8-net 68b17bcc (copied; differences marked
// 'SiFli:'). It can be the same because SiFli compiles the same objects under the same names: src/NetworkStartup.cpp
// unchanged, Arduino's WiFi/WiFiClient (app/net/wifi_sifli.cpp, wifi_client_sifli.cpp), SecureNet's SecureClient
// (app/net/tls_sifli.cpp) with its header-only HTTP, mcp::http* (app/net/https_sifli.cpp).
// bobo-hal ESP32 backend for <bobo/net_wifi.h>: Arduino-ESP32's WiFi object. Every function forwards its
// arguments untouched to the WiFi member it stands for (or to NetworkStartup for the picker's calls), always
// inlined, so a converted call site compiles to the call it replaced; types and constants are Arduino's own.
// Included at the end of <bobo/net_wifi.h>.
#pragma once

#include <NetworkStartup.h>  // and through it <WiFi.h> (see net_types.h)
#include <esp_wifi.h>

#include <type_traits>
#include <utility>

namespace bobo::net::wifi {

using Status = ::wl_status_t;
inline constexpr Status kIdle = WL_IDLE_STATUS;
inline constexpr Status kNoSsid = WL_NO_SSID_AVAIL;
inline constexpr Status kScanCompleted = WL_SCAN_COMPLETED;
inline constexpr Status kConnected = WL_CONNECTED;
inline constexpr Status kConnectFailed = WL_CONNECT_FAILED;
inline constexpr Status kConnectionLost = WL_CONNECTION_LOST;
inline constexpr Status kDisconnected = WL_DISCONNECTED;
inline constexpr Status kStopped = WL_STOPPED;
inline constexpr Status kNoShield = WL_NO_SHIELD;

using Mode = ::wifi_mode_t;
inline constexpr Mode kOff = WIFI_MODE_NULL;
inline constexpr Mode kSta = WIFI_MODE_STA;
inline constexpr Mode kAp = WIFI_MODE_AP;
inline constexpr Mode kApSta = WIFI_MODE_APSTA;

using Auth = ::wifi_auth_mode_t;
inline constexpr Auth kAuthOpen = WIFI_AUTH_OPEN;

using Event = ::arduino_event_id_t;
using EventInfo = ::arduino_event_info_t;
inline constexpr Event kEventStaStart = ARDUINO_EVENT_WIFI_STA_START;
inline constexpr Event kEventStaConnected = ARDUINO_EVENT_WIFI_STA_CONNECTED;
inline constexpr Event kEventStaDisconnected = ARDUINO_EVENT_WIFI_STA_DISCONNECTED;
inline constexpr Event kEventStaGotIp = ARDUINO_EVENT_WIFI_STA_GOT_IP;

inline constexpr int kScanRunning = WIFI_SCAN_RUNNING;
inline constexpr int kScanFailed = WIFI_SCAN_FAILED;

// The Wi-Fi picker's join timeouts (feature/port branch port/wifi-timeouts; ESP32 15000 / 7000). SiFli, measured on
// the board 11-23: radio power-up 3.0 s + scan 2.8 s + the driver's connect 3.9-4.0 s (its own AP search) + DHCP
// 2-3 s; a name-probed rescan adds 2.8 s, a refused connect's retry ~4 s. The page's clock starts before the radio
// is up, so the automatic try needs the power-up inside its budget.
inline constexpr unsigned long kJoinTimeoutMs = 20000;
inline constexpr unsigned long kAutoJoinTimeoutMs = 14000;

BOBO_INLINE bool connected() { return ::WiFi.status() == WL_CONNECTED; }

// One forwarder per WiFi member: same arguments, same overload, same return type and value category.
#define BOBO_NET_WIFI_FORWARD(name, member)                      \
  template <class... A>                                          \
  BOBO_INLINE decltype(auto) name(A&&... a) {                    \
    return ::WiFi.member(std::forward<A>(a)...);                 \
  }
BOBO_NET_WIFI_FORWARD(status, status)
BOBO_NET_WIFI_FORWARD(bssid, BSSID)
BOBO_NET_WIFI_FORWARD(channel, channel)
BOBO_NET_WIFI_FORWARD(localIP, localIP)
BOBO_NET_WIFI_FORWARD(gatewayIP, gatewayIP)
BOBO_NET_WIFI_FORWARD(macAddress, macAddress)
BOBO_NET_WIFI_FORWARD(hostByName, hostByName)
BOBO_NET_WIFI_FORWARD(disconnect, disconnect)
BOBO_NET_WIFI_FORWARD(setAutoReconnect, setAutoReconnect)
BOBO_NET_WIFI_FORWARD(autoReconnect, getAutoReconnect)
BOBO_NET_WIFI_FORWARD(setSleep, setSleep)
BOBO_NET_WIFI_FORWARD(sleepEnabled, getSleep)
BOBO_NET_WIFI_FORWARD(begin, begin)
BOBO_NET_WIFI_FORWARD(startAp, softAP)
BOBO_NET_WIFI_FORWARD(stopAp, softAPdisconnect)
BOBO_NET_WIFI_FORWARD(apIP, softAPIP)
BOBO_NET_WIFI_FORWARD(apClients, softAPgetStationNum)
BOBO_NET_WIFI_FORWARD(removeEvent, removeEvent)
BOBO_NET_WIFI_FORWARD(disconnectReasonName, disconnectReasonName)
#undef BOBO_NET_WIFI_FORWARD

// The station / scan reads with Arduino's exact signatures (both cores: WiFiSTA.h, WiFiScan.h), not the
// perfect-forwarding template: a literal or an int index forwarded as A&& is a reference to a temporary inside the
// template, and GCC then numbers stack slots / picks encodings differently in the pages that call them
// (WifiSelectionActivity::startWifiScan / processWifiScanResults, SettingsActivity::runAction at object level,
// +16 B linked on the S3 through Xtensa relaxation). By-value parameters convert at the call site,
// as the direct WiFi call did.
BOBO_INLINE String ssid() { return ::WiFi.SSID(); }
BOBO_INLINE String ssid(const uint8_t networkItem) { return ::WiFi.SSID(networkItem); }
BOBO_INLINE int8_t rssi() { return ::WiFi.RSSI(); }
BOBO_INLINE int32_t rssi(const uint8_t networkItem) { return ::WiFi.RSSI(networkItem); }
BOBO_INLINE String psk() { return ::WiFi.psk(); }
BOBO_INLINE int16_t scan(const bool async = false, const bool showHidden = false, const bool passive = false,
                         const uint32_t maxMsPerChan = 300, const uint8_t channel = 0, const char* ssid = nullptr,
                         const uint8_t* bssid = nullptr) {
  return ::WiFi.scanNetworks(async, showHidden, passive, maxMsPerChan, channel, ssid, bssid);
}
BOBO_INLINE int16_t scanComplete() { return ::WiFi.scanComplete(); }
BOBO_INLINE void scanDelete() { ::WiFi.scanDelete(); }
BOBO_INLINE wifi_auth_mode_t encryptionType(const uint8_t networkItem) { return ::WiFi.encryptionType(networkItem); }

// events(): the object whose onEvent(handler[, event]) registers a handler and returns its id - Arduino's WiFi
// itself. Not a forwarding function on purpose: a handler passed through one is converted to std::function inside
// it and destroyed there, before the caller stores the returned id (one more stack spill in
// WifiSelectionActivity::onEnter on the S3, +8 B); called on the object, the conversion and the
// temporary's lifetime stay at the call site, as before.
BOBO_INLINE ::WiFiClass& events() { return ::WiFi; }

// mode() reads the current mode (WiFi.getMode()); mode(m) is the raw driver switch (WiFi.mode(m)).
BOBO_INLINE Mode mode() { return ::WiFi.getMode(); }
BOBO_INLINE bool mode(const Mode m) { return ::WiFi.mode(m); }
BOBO_INLINE esp_err_t scanStop() { return ::esp_wifi_scan_stop(); }

// The picker's calls into the network service (src/NetworkStartup).
BOBO_INLINE void beginSelection() { ::NetworkStartup::beginSelection(); }
BOBO_INLINE void endSelection() { ::NetworkStartup::endSelection(); }
BOBO_INLINE void disconnectStation() { ::NetworkStartup::disconnectStation(); }
BOBO_INLINE ::bobo::net::ConnectResult connect(const char* ssid, const char* password) {
  return ::NetworkStartup::connect(ssid, password);
}
BOBO_INLINE bool setMode(GfxRenderer& renderer, const Mode m) { return ::NetworkStartup::setMode(renderer, m); }

}  // namespace bobo::net::wifi

// Compile-time proof that the values are Arduino's own (no code or data is emitted).
static_assert(std::is_same_v<bobo::net::wifi::Mode, wifi_mode_t> && bobo::net::wifi::kSta == WIFI_STA &&
                  bobo::net::wifi::kAp == WIFI_AP && bobo::net::wifi::kOff == WIFI_OFF,
              "Mode and its constants are Arduino's");
static_assert(std::is_same_v<bobo::net::wifi::Status, wl_status_t>, "Status is wl_status_t");
