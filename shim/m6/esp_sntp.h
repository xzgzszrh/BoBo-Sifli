// bobo-sifli shim (SF-M6 names, SF-NET client): the ESP-IDF SNTP API TrustedTime, HalClock and NetworkStartup call.
// Implementation: app/net/sntp_sifli.cpp - a small SNTP (RFC 4330) client over an lwIP UDP socket on its own task,
// started by configTzTime() (Arduino.h), polling the configured servers in turn until one answers, then every hour
// (ESP-IDF's default CONFIG_LWIP_SNTP_UPDATE_DELAY); settimeofday() + the notification callback on each answer.
#pragma once
#include <cstdint>
// What ESP32's esp_sntp.h brings along: FreeRTOS (portMUX_TYPE / portENTER_CRITICAL, reached through lwIP's sys_arch
// in ESP-IDF) and, in the Arduino-ESP32 build, configTzTime(). feature/port 7ab75af2 (step 7 remainder) dropped
// TrustedTime.cpp's own <Arduino.h>, which used to give both on SiFli.
#include <freertos/FreeRTOS.h>

struct timeval;

typedef enum { SNTP_SYNC_STATUS_RESET, SNTP_SYNC_STATUS_COMPLETED, SNTP_SYNC_STATUS_IN_PROGRESS } sntp_sync_status_t;
typedef enum { SNTP_SYNC_MODE_IMMED, SNTP_SYNC_MODE_SMOOTH } sntp_sync_mode_t;
#define SNTP_OPMODE_POLL 0
#define ESP_SNTP_OPMODE_POLL 0
typedef void (*sntp_sync_time_cb_t)(struct timeval* tv);

sntp_sync_status_t sntp_get_sync_status();
void sntp_set_sync_status(sntp_sync_status_t status);
bool esp_sntp_enabled();
inline bool sntp_enabled() { return esp_sntp_enabled(); }
void esp_sntp_stop();
inline void sntp_stop() { esp_sntp_stop(); }
void esp_sntp_init();
inline void esp_sntp_setoperatingmode(int) {}
void esp_sntp_setservername(int index, const char* server);
inline void sntp_set_sync_mode(sntp_sync_mode_t) {}
void sntp_set_time_sync_notification_cb(sntp_sync_time_cb_t cb);
uint32_t sntp_get_sync_interval();

// Last: Arduino.h's configTzTime() calls the functions declared above (and includes this header itself).
#include <Arduino.h>
