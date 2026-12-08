// bobo-sifli SF-NET: local time and the RTC under a POSIX TZ.
//
// The bug (seen on the board, session 3): after SNTP set the clock, time() read 8 h behind (TZ CST-8) and local
// times came out as UTC. Two libraries meet here:
//   - localtime_r()/localtime() are RT-Thread's (components/libc/compilers/common/gmtime_r.c): UTC plus RT-Thread's
//     own tz_set() offset (never set: 0). They ignore TZ.
//   - mktime() is newlib's: it honours TZ (HalClock::setTimezone / configTzTime set it).
//   The RTC driver (bsp/sifli/drivers/drv_rtc.c, drv_common.c) writes the RTC with localtime() and reads it back with
//   mktime(): with TZ set, every read is off by the zone offset. BoBo's own local times (HalClock::localTime, TimeUtils,
//   Lua os.date) used RT-Thread's localtime: UTC.
// The fix keeps the RTC in UTC (what the driver stores with no zone, what the other slot's image expects, and what
// stays right when the user changes the zone) and gives the application newlib's zone rules:
//   1. localtime_r/localtime (--wrap, project-ab/SConstruct) convert with newlib's TZ rules (__gettzinfo, the same
//      data mktime uses), so mktime(localtime(t)) == t, DST included.
//   2. The "rtc" device's control (patched at INIT_COMPONENT): GET_TIME / GET_TIMEVAL undo the offset the driver's
//      mktime() applied; SET_TIME pre-applies it, so the driver's (now zone-aware) localtime() lands on UTC fields.
// Console: bobo_time            time(), gettimeofday(), local and UTC, TZ, RTC
//          bobo_time selftest   localtime/mktime round trips in 4 zones (with DST) + RTC write-back under CST-8
#include <rtdevice.h>
#include <rtthread.h>
#include <finsh.h>

#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
extern "C" {
#include <sys/_tz_structs.h>  // no extern "C" of its own: __gettzinfo is a C function
}

extern "C" {
// newlib internals (libc.a: tzcalc_limits.o, tzlock.o, tzset_r.o); mktime and newlib's localtime_r use them the same way.
int __tzcalc_limits(int year);
void __tz_lock(void);
void __tz_unlock(void);
void _tzset_unlocked(void);
extern int _daylight;
}

namespace {

// newlib's offset (seconds, local = UTC - offset; CST-8: -28800) in force at UTC instant t, and whether it is DST.
long zoneOffsetAt(time_t t, int* dst) {
  struct tm g;
  gmtime_r(&t, &g);
  __tz_lock();
  _tzset_unlocked();
  __tzinfo_type* const tz = __gettzinfo();
  int isDst = 0;
  if (_daylight) {
    const int year = g.tm_year + 1900;
    if (year == tz->__tzyear || __tzcalc_limits(year))
      isDst = tz->__tznorth ? (t >= tz->__tzrule[0].change && t < tz->__tzrule[1].change)
                            : (t >= tz->__tzrule[0].change || t < tz->__tzrule[1].change);
  }
  const long off = isDst ? tz->__tzrule[1].offset : tz->__tzrule[0].offset;
  __tz_unlock();
  if (dst) *dst = isDst;
  return off;
}

rt_err_t (*g_rtcControl)(rt_device_t, int, void*) = nullptr;

rt_err_t rtcControl(rt_device_t dev, int cmd, void* args) {
  switch (cmd) {
    case RT_DEVICE_CTRL_RTC_SET_TIME: {
      // The driver stores localtime(v) = UTC fields of (v - offset(v)): v = t + offset(v), solved by one refinement.
      const time_t t = static_cast<time_t>(*static_cast<rt_uint32_t*>(args));
      time_t v = t + zoneOffsetAt(t, nullptr);
      v = t + zoneOffsetAt(v, nullptr);
      rt_uint32_t raw = static_cast<rt_uint32_t>(v);
      return g_rtcControl(dev, cmd, &raw);
    }
    case RT_DEVICE_CTRL_RTC_GET_TIME: {
      // The driver returned mktime(UTC fields) = t + offset (the offset in force at that local reading).
      const rt_err_t e = g_rtcControl(dev, cmd, args);
      if (e == RT_EOK) {
        const time_t r = static_cast<time_t>(*static_cast<rt_uint32_t*>(args));
        *static_cast<rt_uint32_t*>(args) = static_cast<rt_uint32_t>(r - zoneOffsetAt(r, nullptr));
      }
      return e;
    }
    case RT_DEVICE_CTRL_RTC_GET_TIMEVAL: {
      const rt_err_t e = g_rtcControl(dev, cmd, args);
      if (e == RT_EOK && args) {
        struct timeval* tv = static_cast<struct timeval*>(args);
        tv->tv_sec -= zoneOffsetAt(tv->tv_sec, nullptr);
      }
      return e;
    }
    default:
      return g_rtcControl(dev, cmd, args);
  }
}

int rtcUtcInit() {
  rt_device_t d = rt_device_find("rtc");
  if (!d || !d->control) {
    rt_kprintf("[TIME] no rtc device: the clock keeps the driver's conversions\n");
    return -1;
  }
  if (d->control != rtcControl) {
    g_rtcControl = d->control;
    d->control = rtcControl;
  }
  return 0;
}

}  // namespace

extern "C" struct tm* __wrap_localtime_r(const time_t* t, struct tm* r) {
  if (!t || !r) return nullptr;
  int dst = 0;
  const time_t local = *t - zoneOffsetAt(*t, &dst);
  if (!gmtime_r(&local, r)) return nullptr;
  r->tm_isdst = dst;
  return r;
}

extern "C" struct tm* __wrap_localtime(const time_t* t) {
  static struct tm s;
  return __wrap_localtime_r(t, &s);
}

INIT_COMPONENT_EXPORT(rtcUtcInit);

// ---- console ----------------------------------------------------------------------------------------------------

namespace {

void fmt(char* buf, size_t n, const struct tm& v) { strftime(buf, n, "%Y-%m-%d %H:%M:%S", &v); }

bool rtcRead(rt_uint32_t& out) {
  rt_device_t d = rt_device_find("rtc");
  return d && rt_device_control(d, RT_DEVICE_CTRL_RTC_GET_TIME, &out) == RT_EOK;
}

void report() {
  const time_t now = time(nullptr);
  struct timeval tv = {};
  gettimeofday(&tv, nullptr);
  struct tm l, u;
  localtime_r(&now, &l);
  gmtime_r(&now, &u);
  char ls[24], us[24];
  fmt(ls, sizeof(ls), l);
  fmt(us, sizeof(us), u);
  rt_uint32_t rtc = 0;
  const bool rtcOk = rtcRead(rtc);
  int dst = 0;
  const long off = zoneOffsetAt(now, &dst);
  rt_kprintf("[TIME] time %ld, gettimeofday %ld, rtc %s%lu; UTC %s, local %s (TZ %s, offset %ld s%s), rtc patch %d\n",
             static_cast<long>(now), static_cast<long>(tv.tv_sec), rtcOk ? "" : "?", static_cast<unsigned long>(rtc), us,
             ls, getenv("TZ") ? getenv("TZ") : "-", -off, dst ? " DST" : "", g_rtcControl ? 1 : 0);
}

// localtime -> mktime must give back the instant, local fields must match the zone's known offset.
int roundTrips() {
  struct Zone {
    const char* tz;
    long summer;  // local - UTC on 2026-07-01, seconds
    long winter;  // on 2026-01-15
  };
  static const Zone zones[] = {{"CST-8", 8 * 3600, 8 * 3600},
                               {"UTC0", 0, 0},
                               {"EST5EDT,M3.2.0,M11.1.0", -4 * 3600, -5 * 3600},
                               {"CET-1CEST,M3.5.0,M10.5.0/3", 2 * 3600, 1 * 3600}};
  static const time_t instants[] = {1782864000 /* 2026-07-01 00:00 UTC */, 1768435200 /* 2026-01-15 00:00 UTC */,
                                    1795336673 /* session-3 SNTP answer */};
  char* saved = getenv("TZ") ? strdup(getenv("TZ")) : nullptr;
  int fails = 0, checks = 0;
  for (const Zone& z : zones) {
    setenv("TZ", z.tz, 1);
    tzset();
    for (int i = 0; i < 3; ++i) {
      const time_t t = instants[i];
      struct tm l;
      localtime_r(&t, &l);
      struct tm g;
      gmtime_r(&t, &g);
      struct tm copy = l;
      const time_t back = mktime(&copy);
      // local - UTC from the fields (the days differ by at most one)
      const int day = l.tm_year != g.tm_year ? (l.tm_year > g.tm_year ? 1 : -1)
                                             : (l.tm_yday > g.tm_yday ? 1 : (l.tm_yday < g.tm_yday ? -1 : 0));
      const long diff = day * 86400L + (l.tm_hour - g.tm_hour) * 3600L + (l.tm_min - g.tm_min) * 60L;
      const long want = i == 0 ? z.summer : z.winter;
      const bool ok = back == t && (i == 2 || diff == want);
      ++checks;
      if (!ok) {
        ++fails;
        rt_kprintf("[TIME] FAIL %s t=%ld: mktime %ld, local-UTC %ld (want %ld)\n", z.tz, static_cast<long>(t),
                   static_cast<long>(back), diff, want);
      }
    }
  }
  if (saved) {
    setenv("TZ", saved, 1);
    free(saved);
  } else {
    unsetenv("TZ");
  }
  tzset();
  rt_kprintf("[TIME] localtime/mktime: %d/%d pass\n", checks - fails, checks);
  return fails;
}

// Under CST-8: write the RTC's current reading back, read it again (same second or the next one).
int rtcWriteBack() {
  rt_device_t d = rt_device_find("rtc");
  if (!d) return 1;
  char* saved = getenv("TZ") ? strdup(getenv("TZ")) : nullptr;
  setenv("TZ", "CST-8", 1);
  tzset();
  rt_uint32_t a = 0, b = 0;
  rt_device_control(d, RT_DEVICE_CTRL_RTC_GET_TIME, &a);
  const time_t sys = time(nullptr);
  rt_device_control(d, RT_DEVICE_CTRL_RTC_SET_TIME, &a);
  rt_device_control(d, RT_DEVICE_CTRL_RTC_GET_TIME, &b);
  setenv("TZ", "UTC0", 1);
  tzset();
  rt_uint32_t c = 0;
  rt_device_control(d, RT_DEVICE_CTRL_RTC_GET_TIME, &c);
  if (saved) {
    setenv("TZ", saved, 1);
    free(saved);
  } else {
    unsetenv("TZ");
  }
  tzset();
  const bool ok = b >= a && b - a <= 1 && c >= b && c - b <= 1 && static_cast<rt_uint32_t>(sys) >= a &&
                  static_cast<rt_uint32_t>(sys) - a <= 1;
  rt_kprintf("[TIME] rtc write-back under CST-8: %lu -> %lu, read under UTC0 %lu, time() %ld: %s\n",
             static_cast<unsigned long>(a), static_cast<unsigned long>(b), static_cast<unsigned long>(c),
             static_cast<long>(sys), ok ? "PASS" : "FAIL");
  return ok ? 0 : 1;
}

}  // namespace

static int bobo_time(int argc, char** argv) {
  if (argc > 1 && !strcmp(argv[1], "selftest")) {
    const int f = roundTrips() + rtcWriteBack();
    report();
    rt_kprintf("[TIME] selftest %s\n", f ? "FAILED" : "PASS");
    return f ? 1 : 0;
  }
  report();
  return 0;
}
MSH_CMD_EXPORT(bobo_time, clock: time / local / RTC under TZ; selftest);
