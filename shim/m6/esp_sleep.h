// bobo-sifli (SF-PWR): the ESP-IDF sleep names the shared code reads (src/power/Power.cpp PWR:STAT). On SiFli the
// wake cause of the last start is bobo::power::resetReason() (ResetReason::Wake after a hibernate wake);
// esp_sleep_get_wakeup_cause() maps it: EXT0 (the power key) or TIMER (RTC alarm), UNDEFINED otherwise.
// getCpuFrequencyMhz(): arduino-esp32's esp32-hal-cpu.h (Arduino.h brings it on ESP32; declared here so that
// shim/m6/Arduino.h stays as it is). Implementations: app/power_sifli.cpp.
#pragma once
#include <cstdint>

typedef enum {
  ESP_SLEEP_WAKEUP_UNDEFINED = 0,
  ESP_SLEEP_WAKEUP_ALL,
  ESP_SLEEP_WAKEUP_EXT0,
  ESP_SLEEP_WAKEUP_EXT1,
  ESP_SLEEP_WAKEUP_TIMER,
  ESP_SLEEP_WAKEUP_TOUCHPAD,
  ESP_SLEEP_WAKEUP_ULP,
  ESP_SLEEP_WAKEUP_GPIO,
  ESP_SLEEP_WAKEUP_UART,
} esp_sleep_source_t;
typedef esp_sleep_source_t esp_sleep_wakeup_cause_t;

esp_sleep_wakeup_cause_t esp_sleep_get_wakeup_cause();
uint32_t getCpuFrequencyMhz();
