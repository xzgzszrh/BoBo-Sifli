// bobo-hal SiFli backend: logPrintf() for <bobo/log.h> (LOG_ERR/LOG_INF/LOG_DBG, BOBO_LOGx) and the
// bobo::sys::random64() proposal (<bobo/sys.h>).
#include <bobo/log.h>
#include <bobo/os.h>
#include <bobo/sys.h>
#include <rthw.h>
#include <rtthread.h>

#include <cstdarg>
#include <cstdio>

#include "board.h"

// Same shape as lib/Logging/Logging.cpp on ESP32: "[ms] [LVL] [origin] message" (format ends with \n).
void logPrintf(const char* level, const char* origin, const char* format, ...) {
  char line[256];
  int n = snprintf(line, sizeof(line), "[%lu] [%s] [%s] ", static_cast<unsigned long>(bobo::os::now_ms()), level,
                   origin ? origin : "-");
  if (n < 0) n = 0;
  if (n < static_cast<int>(sizeof(line))) {
    va_list args;
    va_start(args, format);
    vsnprintf(line + n, sizeof(line) - n, format, args);
    va_end(args);
  }
  rt_kprintf("%s", line);
}

namespace bobo::sys {
namespace {
RNG_HandleTypeDef g_rng;
bool g_rngReady;
bool g_rngDead;  // the TRNG timed out once: timers only from then on
uint64_t g_mix = 0x9E3779B97F4A7C15ull;
}  // namespace

uint64_t random64() {
  uint32_t hw[2] = {0, 0};
  {
    rt_base_t level = rt_hw_interrupt_disable();
    if (!g_rngReady && !g_rngDead) {
      g_rng.Instance = TRNG;
      g_rngReady = HAL_RNG_Init(&g_rng) == HAL_OK;
    }
    rt_hw_interrupt_enable(level);
  }
  if (g_rngReady) {
    // As the SDK example (example/hal/rng): a seed, then a random word; the HAL polls with a timeout.
    uint32_t seed = 0;
    for (uint32_t& w : hw) {
      if (HAL_RNG_Generate(&g_rng, &seed, 1) != HAL_OK || HAL_RNG_Generate(&g_rng, &w, 0) != HAL_OK) {
        g_rngReady = false;
        g_rngDead = true;
        break;
      }
    }
  }
  // splitmix64 over the hardware words, the microsecond clock and the previous state.
  uint64_t z = g_mix += 0x9E3779B97F4A7C15ull ^ ((static_cast<uint64_t>(hw[0]) << 32) | hw[1]) ^ bobo::os::now_us();
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}

}  // namespace bobo::sys
