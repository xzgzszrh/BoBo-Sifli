// bobo-sifli shim (SF-M6): the part of <Arduino.h> BoBo's shared sources still lean on (step 7 removes it from
// them): time (millis/micros/delay/yield, = bobo::os), String/Print/Stream (shim/m6), byte/PROGMEM/constrain,
// ESP.* heap queries and restart (sifli_port_prelude.h). No Serial, no pins, no WiFi here.
#pragma once

#include "sifli_port_prelude.h"

#ifdef __cplusplus
#include <bobo/os.h>
#include <bobo/sys.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

#include "freertos/FreeRTOS.h"
#include "Print.h"
#include "Stream.h"
#include "WString.h"

typedef uint8_t byte;
typedef bool boolean;
#ifndef PROGMEM
#define PROGMEM
#endif
#ifndef pgm_read_byte
#define pgm_read_byte(p) (*reinterpret_cast<const uint8_t*>(p))
#define pgm_read_word(p) (*reinterpret_cast<const uint16_t*>(p))
#define pgm_read_dword(p) (*reinterpret_cast<const uint32_t*>(p))
#define pgm_read_ptr(p) (*reinterpret_cast<void* const*>(p))
#endif
#ifndef IRAM_ATTR
#define IRAM_ATTR
#endif

inline void delayMicroseconds(uint32_t us) {
  const uint64_t end = bobo::os::now_us() + us;
  while (bobo::os::now_us() < end) {
  }
}
inline void yield() { bobo::os::yield(); }
template <class T, class L, class H>
constexpr auto constrain(T v, L lo, H hi) -> decltype(v < lo ? lo : (v > hi ? hi : v)) {
  return v < lo ? lo : (v > hi ? hi : v);
}
inline long random(long howBig) { return howBig > 0 ? static_cast<long>(bobo::sys::random64() % howBig) : 0; }
inline long random(long lo, long hi) { return hi > lo ? lo + random(hi - lo) : lo; }
#include "esp_random.h"
#include "esp_sntp.h"
// arduino-esp32 esp32-hal-time (SF-NET): the TZ rule, then SNTP with up to three servers (restarted if running),
// like configTzTime() there (sntp_stop, setservername x3, sntp_init). app/net/sntp_sifli.cpp.
inline void configTzTime(const char* tz, const char* s1 = nullptr, const char* s2 = nullptr, const char* s3 = nullptr) {
  if (tz) {
    setenv("TZ", tz, 1);
    tzset();
  }
  esp_sntp_stop();
  esp_sntp_setservername(0, s1);
  esp_sntp_setservername(1, s2);
  esp_sntp_setservername(2, s3);
  esp_sntp_init();
}
inline void configTime(long, int, const char* = nullptr, const char* = nullptr, const char* = nullptr) {}
// arduino-esp32 esp32-hal-cpu: the HCPU clock (SystemCoreClock is CMSIS's, kept by the SiFli HAL).
extern "C" uint32_t SystemCoreClock;
uint32_t getCpuFrequencyMhz();  // app/power_sifli.cpp (SF-PWR): bobo::power::cpuHz(), the current CPU level
#endif
