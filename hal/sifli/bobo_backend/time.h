// bobo-hal SiFli backend for <bobo/time.h>: libc time() over the on-chip RTC device (RT_USING_RTC).
// Included at the end of <bobo/time.h>.
#pragma once

#include <rtdevice.h>

#include <ctime>

namespace bobo::time {

// The Arduino-shaped clock (feature/port 444f5168, step 7 part 3b; SF-INT): Arduino's types, the same clock as the
// SiFli Arduino shim's ::millis()/::micros()/::delay() (shim/port/sifli_port_prelude.h = bobo::os).
BOBO_INLINE unsigned long millis() { return static_cast<unsigned long>(bobo::os::now_ms()); }
BOBO_INLINE unsigned long micros() { return static_cast<unsigned long>(bobo::os::now_us()); }
BOBO_INLINE void delay(uint32_t ms) { bobo::os::sleep_ms(ms); }
BOBO_INLINE void delayMicroseconds(uint32_t us) {
  const uint64_t t0 = bobo::os::now_us();
  while (bobo::os::now_us() - t0 < us) {
  }
}

BOBO_INLINE bool utcSeconds(int64_t& out) {
  out = static_cast<int64_t>(::time(nullptr));
  return out >= kValidUtcFloor;
}

BOBO_INLINE bool setUtcSeconds(int64_t utc) {
  rt_device_t rtc = rt_device_find("rtc");
  time_t t = static_cast<time_t>(utc);
  return rtc && rt_device_control(rtc, RT_DEVICE_CTRL_RTC_SET_TIME, &t) == RT_EOK;
}

}  // namespace bobo::time
