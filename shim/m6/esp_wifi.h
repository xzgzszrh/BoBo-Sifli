// bobo-sifli shim (SF-NET): the esp_wifi calls BoBo's shared sources make next to Arduino's WiFi (NetworkStartup:
// modem sleep, the joined AP for the direct-join hint; the picker: stop a scan). Implementation:
// app/net/wifi_sifli.cpp, on the same RT-WLAN station as WiFi.
#pragma once

#include <cstdint>

#include "WiFi.h"
#include "esp_err.h"

typedef struct {
  uint8_t bssid[6];
  uint8_t ssid[33];
  uint8_t primary;  // channel
  int8_t rssi;
  wifi_auth_mode_t authmode;
} wifi_ap_record_t;

esp_err_t esp_wifi_set_ps(wifi_ps_type_t type);
esp_err_t esp_wifi_get_ps(wifi_ps_type_t* type);
// ESP_OK with the AP the station is joined to; ESP_FAIL when not joined.
esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t* ap);
esp_err_t esp_wifi_scan_stop();
