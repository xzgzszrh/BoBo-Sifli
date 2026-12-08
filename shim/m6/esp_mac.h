// bobo-sifli shim (SF-M6, SF-INT 11-22): esp_read_mac / esp_efuse_mac_get_default - what BoBo reads as the device's
// MAC: the BoBo Cloud hardware ID (bobocloud::hardwareId), the XiaoZhi device ID and host name, and the key of
// ObfuscationUtils (stored passwords / tokens). SF-M6 answered one fixed locally administered address on every
// board; since SF-INT it is per chip (the eFuse chip UID folded to 48 bits, bobo::sys::efuse_mac()), with ESP32's
// offsets for the other interfaces, and the card's values under the old fixed key are re-keyed once at boot
// (app/identity_sifli.cpp). Not a security boundary on either platform (ObfuscationUtils says obfuscation).
#pragma once
#include <cstdint>
#include <cstring>
#include "esp_err.h"
typedef enum { ESP_MAC_WIFI_STA, ESP_MAC_WIFI_SOFTAP, ESP_MAC_BT, ESP_MAC_ETH, ESP_MAC_BASE } esp_mac_type_t;
esp_err_t bobo_sifli_read_mac(uint8_t* mac, esp_mac_type_t type);  // app/identity_sifli.cpp
inline esp_err_t esp_read_mac(uint8_t* mac, esp_mac_type_t type) { return bobo_sifli_read_mac(mac, type); }
inline esp_err_t esp_efuse_mac_get_default(uint8_t* mac) { return esp_read_mac(mac, ESP_MAC_BASE); }
inline esp_err_t esp_base_mac_addr_get(uint8_t* mac) { return esp_read_mac(mac, ESP_MAC_BASE); }
