// bobo-sifli SF-GAPS: ESP-IDF's eFuse field table names (see esp_efuse.h): no USER_DATA block on the SF32LB57.
#pragma once

#include "esp_efuse.h"

inline const esp_efuse_desc_t* const ESP_EFUSE_USER_DATA[] = {nullptr};
