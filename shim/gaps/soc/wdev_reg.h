// bobo-sifli SF-GAPS: arduinoWebSockets seeds Arduino's random() from the ESP32 RNG register
// (randomSeed(REG_READ(WDEV_RND_REG))) when this header exists - without it the library would read the fixed ESP32
// address 0x3ff75144, which is not a register on the SF32LB57. Here the "register" is esp_random() (bobo::sys TRNG).
#pragma once

#include "esp_random.h"

#define WDEV_RND_REG 0
#ifndef REG_READ
#define REG_READ(reg) esp_random()
#endif
