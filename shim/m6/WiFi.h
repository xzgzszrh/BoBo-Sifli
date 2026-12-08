// bobo-sifli shim (SF-M6 names, SF-NET radio): the arduino-esp32 WiFi surface BoBo's shared sources name
// (NetworkStartup, the Wi-Fi picker, status lines), on the SF32LB57's AIC8800D40-N through RT-Thread WLAN
// (wlan0 / netdev "w0", lwIP 2.1.2). Implementation: app/net/wifi_sifli.cpp. The behaviour callers rely on is
// arduino-esp32's: mode() switches the radio on/off and blocks while it does (firmware load on SiFli), begin()
// starts a join and returns at once (WL_DISCONNECTED), status() is a cached state (no driver call) that becomes
// WL_CONNECTED when the station has its address, scanNetworks(true) scans in the background (scanComplete()),
// events are delivered on a worker task (never on the WLAN thread). Station only: softAP() fails (the LAN
// file-transfer server is not ported).
#pragma once

#include <cstdint>
#include <cstring>
#include <functional>

#include "Arduino.h"
#include "IPAddress.h"

typedef enum {
  WL_NO_SHIELD = 255,
  WL_STOPPED = 254,
  WL_IDLE_STATUS = 0,
  WL_NO_SSID_AVAIL = 1,
  WL_SCAN_COMPLETED = 2,
  WL_CONNECTED = 3,
  WL_CONNECT_FAILED = 4,
  WL_CONNECTION_LOST = 5,
  WL_DISCONNECTED = 6
} wl_status_t;

typedef enum { WIFI_MODE_NULL = 0, WIFI_MODE_STA, WIFI_MODE_AP, WIFI_MODE_APSTA, WIFI_MODE_MAX } wifi_mode_t;
#define WIFI_OFF WIFI_MODE_NULL
#define WIFI_STA WIFI_MODE_STA
#define WIFI_AP WIFI_MODE_AP
#define WIFI_AP_STA WIFI_MODE_APSTA
typedef enum { WIFI_PS_NONE, WIFI_PS_MIN_MODEM, WIFI_PS_MAX_MODEM } wifi_ps_type_t;
typedef enum {
  WIFI_AUTH_OPEN = 0,
  WIFI_AUTH_WEP,
  WIFI_AUTH_WPA_PSK,
  WIFI_AUTH_WPA2_PSK,
  WIFI_AUTH_WPA_WPA2_PSK,
  WIFI_AUTH_ENTERPRISE,
  WIFI_AUTH_WPA3_PSK,
  WIFI_AUTH_WPA2_WPA3_PSK,
  WIFI_AUTH_MAX
} wifi_auth_mode_t;
typedef enum { WIFI_IF_STA = 0, WIFI_IF_AP } wifi_interface_t;
typedef enum { WIFI_FAST_SCAN = 0, WIFI_ALL_CHANNEL_SCAN } wifi_scan_method_t;
typedef enum { WIFI_CONNECT_AP_BY_SIGNAL = 0, WIFI_CONNECT_AP_BY_SECURITY } wifi_sort_method_t;
#define WIFI_PROTOCOL_11B 1
#define WIFI_PROTOCOL_11G 2
#define WIFI_PROTOCOL_11N 4
#define WIFI_PROTOCOL_11AX 0x20
#define WIFI_SCAN_RUNNING (-1)
#define WIFI_SCAN_FAILED (-2)

// ESP-IDF wifi_err_reason_t values (802.11 reason codes + ESP-IDF's own 200+), so a picker's message for a
// reason reads the same on both chips. SiFli maps RT-WLAN results onto them (wifi_sifli.cpp).
typedef enum {
  WIFI_REASON_UNSPECIFIED = 1,
  WIFI_REASON_AUTH_EXPIRE = 2,
  WIFI_REASON_AUTH_LEAVE = 3,
  WIFI_REASON_ASSOC_EXPIRE = 4,
  WIFI_REASON_ASSOC_TOOMANY = 5,
  WIFI_REASON_NOT_AUTHED = 6,
  WIFI_REASON_NOT_ASSOCED = 7,
  WIFI_REASON_ASSOC_LEAVE = 8,
  WIFI_REASON_DISASSOC_INACTIVITY = 4,
  WIFI_REASON_MIC_FAILURE = 14,
  WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT = 15,
  WIFI_REASON_802_1X_AUTH_FAILED = 23,
  WIFI_REASON_BEACON_TIMEOUT = 200,
  WIFI_REASON_NO_AP_FOUND = 201,
  WIFI_REASON_AUTH_FAIL = 202,
  WIFI_REASON_ASSOC_FAIL = 203,
  WIFI_REASON_HANDSHAKE_TIMEOUT = 204,
  WIFI_REASON_CONNECTION_FAIL = 205,
  WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY = 210,
  WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD = 211,
  WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD = 212,
} wifi_err_reason_t;

typedef enum {
  ARDUINO_EVENT_WIFI_READY = 0,
  ARDUINO_EVENT_WIFI_SCAN_DONE,
  ARDUINO_EVENT_WIFI_STA_START,
  ARDUINO_EVENT_WIFI_STA_STOP,
  ARDUINO_EVENT_WIFI_STA_CONNECTED,
  ARDUINO_EVENT_WIFI_STA_DISCONNECTED,
  ARDUINO_EVENT_WIFI_STA_AUTHMODE_CHANGE,
  ARDUINO_EVENT_WIFI_STA_GOT_IP,
  ARDUINO_EVENT_WIFI_STA_GOT_IP6,
  ARDUINO_EVENT_WIFI_STA_LOST_IP,
  ARDUINO_EVENT_WIFI_AP_START,
  ARDUINO_EVENT_WIFI_AP_STOP,
  ARDUINO_EVENT_MAX
} arduino_event_id_t;
typedef arduino_event_id_t WiFiEvent_t;
// The members BoBo reads (ESP-IDF wifi_event_sta_connected_t / _disconnected_t / ip_event_got_ip_t).
struct arduino_event_info_t {
  struct {
    uint8_t ssid[32];
    uint8_t ssid_len;
    uint8_t bssid[6];
    uint8_t channel;
    wifi_auth_mode_t authmode;
  } wifi_sta_connected;
  struct {
    uint8_t ssid[32];
    uint8_t ssid_len;
    uint8_t bssid[6];
    uint8_t reason;
    int8_t rssi;
  } wifi_sta_disconnected;
  struct {
    struct {
      uint32_t ip, netmask, gw;
    } ip_info;
  } got_ip;
};
typedef arduino_event_info_t WiFiEventInfo_t;
typedef int wifi_event_id_t;
using WiFiEventCb = void (*)(arduino_event_id_t);
using WiFiEventFuncCb = std::function<void(arduino_event_id_t, arduino_event_info_t)>;
using WiFiEventSysCb = void (*)(void*);

class WiFiClass {
 public:
  // --- radio and station ---
  wl_status_t status() const;
  bool isConnected() const { return status() == WL_CONNECTED; }
  wifi_mode_t getMode() const;
  bool mode(wifi_mode_t m);
  bool enableSTA(bool enable);
  wl_status_t begin(const char* ssid = nullptr, const char* passphrase = nullptr, int32_t channel = 0,
                    const uint8_t* bssid = nullptr, bool connect = true);
  bool disconnect(bool wifioff = false, bool eraseap = false, unsigned long timeoutLength = 100);
  bool reconnect();
  bool setAutoReconnect(bool on);
  bool getAutoReconnect() const;
  bool setSleep(bool on);
  bool setSleep(wifi_ps_type_t type);
  wifi_ps_type_t getSleep() const;
  bool setHostname(const char* name);
  const char* getHostname() const;
  void persistent(bool) {}
  void setScanMethod(wifi_scan_method_t) {}
  void setSortMethod(wifi_sort_method_t) {}

  // --- the current station link (empty / 0 when not joined) ---
  String SSID() const;
  String psk() const;
  int8_t RSSI() const;
  int32_t channel() const;
  uint8_t* BSSID(uint8_t* bssid = nullptr) const;
  String BSSIDstr() const;
  IPAddress localIP() const;
  IPAddress gatewayIP() const;
  IPAddress subnetMask() const;
  IPAddress dnsIP(uint8_t i = 0) const;
  IPAddress softAPIP() const { return IPAddress(); }
  String macAddress() const;
  uint8_t* macAddress(uint8_t* mac) const;

  // --- scan (results stay until scanDelete() or the next scan) ---
  int16_t scanNetworks(bool async = false, bool show_hidden = false, bool passive = false,
                       uint32_t max_ms_per_chan = 300, uint8_t channel = 0, const char* ssid = nullptr,
                       const uint8_t* bssid = nullptr);
  int16_t scanComplete() const;
  void scanDelete();
  String SSID(uint8_t i) const;
  int32_t RSSI(uint8_t i) const;
  int32_t channel(uint8_t i) const;
  wifi_auth_mode_t encryptionType(uint8_t i) const;
  uint8_t* BSSID(uint8_t i, uint8_t* bssid = nullptr) const;
  String BSSIDstr(uint8_t i) const;

  // --- access point: not on SiFli yet ---
  bool softAP(const char*, const char* = nullptr, int = 1, int = 0, int = 4, bool = false) { return false; }
  bool softAPdisconnect(bool = false) { return true; }
  uint8_t softAPgetStationNum() const { return 0; }

  int hostByName(const char* host, IPAddress& result);
  wifi_event_id_t onEvent(WiFiEventCb cb, arduino_event_id_t event = ARDUINO_EVENT_MAX);
  wifi_event_id_t onEvent(WiFiEventFuncCb cb, arduino_event_id_t event = ARDUINO_EVENT_MAX);
  void removeEvent(wifi_event_id_t id);
  static const char* disconnectReasonName(wifi_err_reason_t reason);
  static const char* disconnectReasonName(uint8_t reason) {
    return disconnectReasonName(static_cast<wifi_err_reason_t>(reason));
  }
};

extern WiFiClass WiFi;
