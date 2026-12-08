// bobo-sifli SF-GAPS: console for the ported shared-code gaps.
//   bobo_gaps transfer   open 传输 (the LAN file-transfer page) the way the 应用 grid's 传输 does
//                        (ActivityManager::goToFileTransfer, on the UI loop)
//   bobo_gaps about      open 设置 > 系统 > 关于 (AboutActivity)
//   bobo_gaps net        the NetworkServer / NetworkClient counters (connections, bytes, send timeouts)
//   bobo_gaps hash       MD5Builder / SHA1Builder self-test (RFC 1321, FIPS 180-1 vectors)
#include <GfxRenderer.h>
#include <HalSystem.h>
#include <Logging.h>
#include <Memory.h>
#include <finsh.h>
#include <rtthread.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "MappedInputManager.h"
#include "activities/ActivityManager.h"
#include "activities/settings/AboutActivity.h"

extern MappedInputManager mappedInputManager;
extern GfxRenderer renderer;

namespace gaps {
int hashSelfTest(void (*say)(const char*));
int aesSelfTest(void (*say)(const char*));
uint32_t psramZbssBytes();
namespace netstat {
extern uint32_t accepted;
extern uint32_t listenFailed;
extern uint64_t bytesIn;
extern uint64_t bytesOut;
extern uint32_t sendTimeouts;
}  // namespace netstat
namespace mdnsstat {
extern uint32_t queries;
extern uint32_t answers;
extern uint32_t announces;
}  // namespace mdnsstat
}  // namespace gaps

namespace {
std::atomic<int> g_uiRequest{0};
enum : int { kNone = 0, kTransfer = 1, kAbout = 2 };
}  // namespace

// Called from bobo_app_sifli_poll_console() on BoBo's UI loop.
void bobo_gaps_poll_ui() {
  const int r = g_uiRequest.exchange(kNone);
  if (r == kTransfer) {
    rt_kprintf("BOBO_GAPS transfer: goToFileTransfer at %lu ms\n", static_cast<unsigned long>(rt_tick_get()));
    activityManager.goToFileTransfer();
  } else if (r == kAbout) {
    activityManager.replaceActivity(makeUniqueNoThrow<AboutActivity>(renderer, mappedInputManager));
  }
}

static void say(const char* line) { rt_kprintf("BOBO_GAPS %s\n", line); }

static int bobo_gaps(int argc, char** argv) {
  const char* what = argc > 1 ? argv[1] : "";
  if (!strcmp(what, "transfer")) {
    g_uiRequest.store(kTransfer);
    rt_kprintf("BOBO_GAPS transfer requested (UI loop)\n");
  } else if (!strcmp(what, "about")) {
    g_uiRequest.store(kAbout);
    rt_kprintf("BOBO_GAPS about requested (UI loop)\n");
  } else if (!strcmp(what, "net")) {
    using namespace gaps::netstat;
    rt_kprintf("BOBO_GAPS net accepted=%lu listen_failed=%lu in=%lu out=%lu send_timeouts=%lu\n",
               static_cast<unsigned long>(accepted), static_cast<unsigned long>(listenFailed),
               static_cast<unsigned long>(bytesIn), static_cast<unsigned long>(bytesOut),
               static_cast<unsigned long>(sendTimeouts));
    rt_kprintf("BOBO_GAPS psram_zbss=%lu B\n", static_cast<unsigned long>(gaps::psramZbssBytes()));
    rt_kprintf("BOBO_GAPS mdns queries=%lu answers=%lu announces=%lu\n",
               static_cast<unsigned long>(gaps::mdnsstat::queries), static_cast<unsigned long>(gaps::mdnsstat::answers),
               static_cast<unsigned long>(gaps::mdnsstat::announces));
  } else if (!strcmp(what, "crash")) {
    // HalSystem on SiFli (app/gaps/hal_system_sifli.cpp): bobo_pwr reboot panic makes one to look at.
    rt_kprintf("BOBO_GAPS crash rebooted_from_panic=%d reason=\"%s\"\n", HalSystem::isRebootFromPanic() ? 1 : 0,
               HalSystem::getPanicInfo(false).c_str());
    if (argc > 2 && !strcmp(argv[2], "report")) {
      const std::string full = HalSystem::getPanicInfo(true);
      for (size_t off = 0; off < full.size(); off += 200) rt_kprintf("%.*s", 200, full.c_str() + off);
      rt_kprintf("\n");
    }
  } else if (!strcmp(what, "hash")) {
    const int fail = gaps::hashSelfTest(say) + gaps::aesSelfTest(say);
    rt_kprintf("BOBO_GAPS hash+aes %s (%d failed)\n", fail ? "FAIL" : "ok", fail);
  } else {
    rt_kprintf("usage: bobo_gaps transfer|about|net|hash|crash [report]\n");
  }
  return 0;
}
MSH_CMD_EXPORT(bobo_gaps, SF-GAPS: transfer | about | net | hash);
