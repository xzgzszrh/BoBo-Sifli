// bobo-sifli shim (SF-M6): task watchdog calls (TaskWatchdog.h) - no per-task watchdog on SiFli yet (step 6).
#pragma once
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
inline esp_err_t esp_task_wdt_add(TaskHandle_t) { return ESP_OK; }
inline esp_err_t esp_task_wdt_delete(TaskHandle_t) { return ESP_OK; }
inline esp_err_t esp_task_wdt_reset() { return ESP_OK; }
inline esp_err_t esp_task_wdt_status(TaskHandle_t) { return ESP_ERR_NOT_FOUND; }
