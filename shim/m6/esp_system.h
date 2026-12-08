// bobo-sifli shim (SF-M6): the ESP-IDF system calls BoBo sources name (esp_restart, reset reason, heap size).
#pragma once

#include <bobo/sys.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_random.h"

typedef enum {
  ESP_RST_UNKNOWN,
  ESP_RST_POWERON,
  ESP_RST_EXT,
  ESP_RST_SW,
  ESP_RST_PANIC,
  ESP_RST_INT_WDT,
  ESP_RST_TASK_WDT,
  ESP_RST_WDT,
  ESP_RST_DEEPSLEEP,
  ESP_RST_BROWNOUT,
  ESP_RST_SDIO,
  ESP_RST_USB,
  ESP_RST_JTAG
} esp_reset_reason_t;

// SF-INT: the board description XiaozhiBackend posts (chip_model_name, application.idf_version; the xiaozhi.me device
// list shows them) - the chip and SDK this firmware really runs on, not an ESP-IDF target.
#ifndef CONFIG_IDF_TARGET
#define CONFIG_IDF_TARGET "sf32lb57"
#endif
inline const char* esp_get_idf_version() { return "SiFli-SDK (RT-Thread)"; }

inline void esp_restart() { bobo::sys::restart(); }
inline esp_reset_reason_t esp_reset_reason() { return ESP_RST_POWERON; }
