// bobo-sifli SF-INT: integration console (measurements on the board; nothing here is on a user path).
//   bobo_int sys     the step-7 3b bobo::sys / bobo::time backend values (psram, flash, per-chip id, chip, clock)
#include <bobo/os.h>
#include <bobo/sys.h>
#include <bobo/time.h>
#include <finsh.h>
#include <rtthread.h>

#include <cstdlib>
#include <cstring>
#include <string>

#include "network/BoBoCloud.h"

namespace {

void printSys() {
  const uint64_t id = bobo::sys::efuse_mac();
  const unsigned long ms0 = bobo::time::millis(), us0 = bobo::time::micros();
  bobo::time::delayMicroseconds(1000);
  const unsigned long us1 = bobo::time::micros();
  bobo::time::delay(20);
  const unsigned long ms1 = bobo::time::millis();
  rt_kprintf("BOBO_INT sys psram_size=%lu free_psram=%lu max_alloc_psram=%lu flash_size=%lu chip=%s rev=0x%02x\n",
             static_cast<unsigned long>(bobo::sys::psram_size()), static_cast<unsigned long>(bobo::sys::free_psram()),
             static_cast<unsigned long>(bobo::sys::max_alloc_psram()),
             static_cast<unsigned long>(bobo::sys::flash_size()), bobo::sys::chip_model(),
             static_cast<unsigned>(bobo::sys::chip_revision()));
  // The per-chip id is printed with its middle bytes masked: enough to see it is set and stable across boots.
  rt_kprintf("BOBO_INT sys efuse_mac=%02x:**:**:**:**:%02x (nonzero=%d) delayMicroseconds(1000)=%lu us delay(20)=%lu ms "
             "free_heap=%lu max_alloc_heap=%lu\n",
             static_cast<unsigned>(id & 0xFF), static_cast<unsigned>((id >> 40) & 0xFF), id != 0 ? 1 : 0, us1 - us0,
             ms1 - ms0, static_cast<unsigned long>(bobo::sys::free_heap()),
             static_cast<unsigned long>(bobo::sys::max_alloc_heap()));
}

// BoBo Cloud state without personal data: flags, and whether an owner / token exist (no name, ID or token printed).
void printCloud(const char* why) {
  const bobocloud::Status s = bobocloud::status();
  const std::string hw = bobocloud::hardwareId();
  rt_kprintf("BOBO_INT cloud %s hw=%.7s***%s registered=%d bound=%d owner=%s last_checkin_ok=%d age=%lu s channel=%s "
             "update=%d\n",
             why, hw.c_str(), hw.size() > 2 ? hw.c_str() + hw.size() - 2 : "", s.registered ? 1 : 0, s.bound ? 1 : 0,
             s.ownerName.empty() ? "none" : "set", s.lastCheckinOk ? 1 : 0,
             s.lastCheckinMs ? static_cast<unsigned long>((bobo::os::now_ms() - s.lastCheckinMs) / 1000) : 0ul,
             s.channel.empty() ? "-" : s.channel.c_str(), s.updateAvailable ? 1 : 0);
}

void checkinThread(void*) {
  const uint32_t t0 = bobo::os::now_ms();
  const bool ok = bobocloud::checkin("online");
  rt_kprintf("BOBO_INT checkin %s in %lu ms\n", ok ? "ok" : "FAILED", static_cast<unsigned long>(bobo::os::now_ms() - t0));
  printCloud("after");
}

}  // namespace

static void bobo_int(int argc, char** argv) {
  const char* sub = argc > 1 ? argv[1] : "";
  if (!strcmp(sub, "sys")) {
    printSys();
    return;
  }
  if (!strcmp(sub, "cloud")) {
    printCloud("now");
    return;
  }
  if (!strcmp(sub, "checkin")) {  // what the BoBo account page's refresh does, from a 12 KiB worker (TLS)
    rt_thread_t th = rt_thread_create("bobo_ci", checkinThread, nullptr, 12 * 1024, 20, 10);
    if (th) rt_thread_startup(th);
    return;
  }
  rt_kprintf("usage: bobo_int sys | cloud | checkin\n");
}
MSH_CMD_EXPORT(bobo_int, SF-INT integration console: bobo_int sys | cloud | checkin);
