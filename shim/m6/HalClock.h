// bobo-sifli (SF-M6): SiFli backend of lib/hal/HalClock.h (same public surface; app/hal_clock_sifli.cpp).
// The SF32LB57 RTC keeps time through RT-Thread's "rtc" device (newlib time()); no NTP before step 8.
#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>

class HalClock;
extern HalClock halClock;

class HalClock {
 public:
  void begin();
  bool isAvailable() const { return time(nullptr) >= 1735689600LL; }
  void setTimezone(const char* posixTz);
  bool localTime(struct tm& out) const;
  bool getTime(uint8_t& hour, uint8_t& minute) const;
  bool formatTime(char* buf, size_t bufSize, bool use12Hour = false) const;
  bool syncFromNTP() { return false; }
  bool rtcEpoch(int64_t& out) const;
};
