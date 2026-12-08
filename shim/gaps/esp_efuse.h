// bobo-sifli SF-GAPS: the ESP-IDF eFuse read the 传输 status API makes (CrossPointWebServer::handleStatus: the
// factory serial number a manufacturer burns into ESP32's USER_DATA block). The SF32LB57 board has no such field:
// the read fails and the page shows "Not found", what an ESP32 without a burnt serial shows.
#pragma once

#include <cstddef>

#include "esp_err.h"

typedef struct esp_efuse_desc_s esp_efuse_desc_t;

inline esp_err_t esp_efuse_read_field_blob(const esp_efuse_desc_t* const*, void*, size_t) {
  return ESP_ERR_NOT_SUPPORTED;
}
