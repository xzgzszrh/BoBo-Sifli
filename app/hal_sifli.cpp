// bobo-sifli SF-M6: SiFli implementations of the lib/hal singletons BoBo's screens read (shim/m6 headers with
// the ESP32 classes' public surface): power (battery + power saving: step 6), clock (RTC through newlib time()),
// tilt sensor (none on this board), the log console (Logging.h's logSerial) and the crash-log ring.
#include <HalClock.h>
#include <HalPowerManager.h>
#include <HalTiltSensor.h>
#include <Logging.h>
#include <bobo/display.h>
#include <rtdevice.h>
#include <rtthread.h>
#include <sys/time.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

// HalPowerManager (battery, lock, power-off): app/power_sifli.cpp (SF-PWR, step 6).
HalClock halClock;
HalTiltSensor halTiltSensor;
SifliConsole sifliConsole;

// ---- clock: the SF32LB57 RTC behind newlib time() --------------------------------------------------------------
void HalClock::begin() {}
void HalClock::setTimezone(const char* posixTz) {
  setenv("TZ", posixTz && *posixTz ? posixTz : "UTC0", 1);
  tzset();
}
bool HalClock::localTime(struct tm& out) const {
  if (!isAvailable()) return false;
  const time_t now = time(nullptr);
  return localtime_r(&now, &out) != nullptr;
}
bool HalClock::getTime(uint8_t& hour, uint8_t& minute) const {
  struct tm t;
  if (!localTime(t)) return false;
  hour = static_cast<uint8_t>(t.tm_hour);
  minute = static_cast<uint8_t>(t.tm_min);
  return true;
}
bool HalClock::formatTime(char* buf, size_t bufSize, bool use12Hour) const {
  uint8_t h, m;
  if (!buf || !getTime(h, m)) return false;
  if (use12Hour)
    snprintf(buf, bufSize, "%u:%02u %s", h % 12 ? h % 12 : 12, m, h < 12 ? "AM" : "PM");
  else
    snprintf(buf, bufSize, "%02u:%02u", h, m);
  return true;
}
bool HalClock::rtcEpoch(int64_t& out) const {
  const time_t now = time(nullptr);
  if (now < 1735689600LL) return false;  // never set (no NTP before step 8, no backup battery read yet)
  out = now;
  return true;
}

// newlib here has no settimeofday (TrustedTime sets the clock with it): the RTC device's time.
extern "C" int settimeofday(const struct timeval* tv, const struct timezone*) {
  if (!tv) return -1;
  rt_device_t rtc = rt_device_find("rtc");
  time_t t = tv->tv_sec;
  return rtc && rt_device_control(rtc, RT_DEVICE_CTRL_RTC_SET_TIME, &t) == RT_EOK ? 0 : -1;
}

// ---- console -----------------------------------------------------------------------------------------------------
size_t SifliConsole::write(uint8_t c) {
  const char s[2] = {static_cast<char>(c), 0};
  rt_kprintf("%s", s);
  return 1;
}
size_t SifliConsole::write(const uint8_t* buf, size_t n) {
  char chunk[129];
  size_t done = 0;
  while (done < n) {
    const size_t k = n - done < 128 ? n - done : 128;
    memcpy(chunk, buf + done, k);
    chunk[k] = 0;
    rt_kprintf("%s", chunk);
    done += k;
  }
  return n;
}

std::string getLastLogs() { return std::string(); }
void clearLastLogs() {}
