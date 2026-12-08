// bobo-sifli SF-DISP: display performance switches and diagnostics (console bobo_disp). Every switch is RAM only
// and defaults to the shipped behaviour; they exist so one image can measure before/after in one session.
//   bobo_disp                       state + counters
//   bobo_disp cfg <hold> <retries> <fused> <copy> <ink4>   all A/B switches in one command (board time)
//   bobo_disp hold <ms>             power hold after a refresh (driver; 0 = power down at once, the old way)
//   bobo_disp tpscfg <min> [retries] [retry_sleep]   TPS65185 wake: min SLEEP before a wake, retries, SLEEP between
//   bobo_disp tps <gap_ms> <n>      n panel power-up/down cycles with gap_ms between (driver idle only): failed wakes
//   bobo_disp wave [mode]           per frame of a waveform mode: LUT entries that drive (all / black-white targets)
//   bobo_disp fused 0|1             fused compose/merge + diff passes (hal_display_sifli.cpp)
//   bobo_disp copy 0|1              block-wise Gray4 chunk copy in the driver
//   bobo_disp trim 0|1              skip idle waveform frames (keeps one trailing zero frame; off by default)
//   bobo_disp copytest [rounds]     block-wise copy vs the SF-M6 loop on random scratch buffers
//   bobo_disp ink4 0|1              the reader's one-pass 16-level page (HalDisplay::supportsInk4)
//   bobo_disp ghost 0|1             U-08: leaving a screen with greys on the glass = one whole-frame GC16 (default 1;
//                                   0 = the old merge/DU, for an A/B photo). Log: BOBO_GHOST, BOBO_COMMIT what=ghost_clean
//   bobo_disp layer 0|1             U-09: the reader's chrome over its grey page as a layer (default 1; 0 = the U-08
//                                   pixel merge that let the page show through). Log: BOBO_GHOST overlay=...
//   bobo_disp layerdu 0|1           U-09: DU even where a changed pixel was grey (default 0: GL16_FAST there)
//   bobo_disp ovclean 0|1           U-09: the grey page brought back over chrome / another screen = one GC16 (default
//                                   1; rect when the page outside the chrome is unchanged). Log: BOBO_GHOST overlay_close
//   bobo_disp refresh <idx>|restore CrossPointSettings::refreshFrequency in RAM (0 = every page a cleanup page;
//                                   restore = the value before the first change)
//   bobo_disp crc                   FNV-1a of the Gray4 and the 1-bit frames (frame identity across A/B runs)
//   bobo_disp last                  lastStats() of the last refresh
//   bobo_disp gcgrey <n> <gap_ms>   the reader's cleanup page without a book: n x (GC16 of the 1-bit frame with an 8x8
//                                   corner block flipped, gap_ms, the same picture as Gray4 with the block back by
//                                   GL16_FAST) - the back-to-back wake that failed; then the screen repaints
//   bobo_disp sysaa [on 0|1] [quick 0|1]   USERFIX2 system-wide text AA (components/SystemTextAa.h): counters;
//                                   on = 设置 › 显示 › 系统界面抗锯齿 in RAM (the settings page saves it); quick 0 =
//                                   every present grey, quick updates included (default 1: black and white, grey once
//                                   still). Log: BOBO_AA path=ink4ui
#include <finsh.h>
#include <rtthread.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <bobo/mem.h>

#include "CrossPointSettings.h"
#include "activities/Activity.h"  // before ActivityManager.h (its unique_ptr<Activity> members)
#include "activities/ActivityManager.h"
#include "activities/RenderLock.h"
#include "bobo_app_sifli.h"
#include "sifli_hal.h"
#if __has_include("components/SystemTextAa.h")  // the shared-code snapshot has it (USERFIX2 system-wide text AA)
#include "components/SystemTextAa.h"
#define BOBO_HAS_SYSTEM_TEXT_AA 1
#else
#define BOBO_HAS_SYSTEM_TEXT_AA 0
#endif

extern "C" {
#include "epd_panel_stats.h"
}

namespace {
uint32_t fnv(const uint8_t* p, size_t n) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619u;
  return h;
}

void printWave(int mode) {
  // Diagnostics: the buffers live in PSRAM (no static SRAM, little console stack).
  struct Buf {
    uint8_t all[64], bin[64];
    char a[64 * 4 + 1], b[64 * 4 + 1];
  };
  Buf* buf = static_cast<Buf*>(bobo::mem::alloc(sizeof(Buf), bobo::mem::Psram));
  if (!buf) return;
  uint8_t* all = buf->all;
  uint8_t* bin = buf->bin;
  char* a = buf->a;
  char* b = buf->b;
  const int frames = epd_panel_wave_activity(mode, all, bin, sizeof(buf->all));
  if (frames < 0) {
    rt_kprintf("BOBO_DISP wave mode=%d error %d (panel busy?)\n", mode, frames);
    bobo::mem::free(buf);
    return;
  }
  int pa = 0, pb = 0, f0 = -1, f1 = -1, b0 = -1, b1 = -1;
  for (int f = 0; f < frames; ++f) {
    pa += snprintf(a + pa, sizeof(buf->a) - pa, "%s%u", f ? "," : "", all[f]);
    pb += snprintf(b + pb, sizeof(buf->b) - pb, "%s%u", f ? "," : "", bin[f]);
    if (all[f]) {
      if (f0 < 0) f0 = f;
      f1 = f;
    }
    if (bin[f]) {
      if (b0 < 0) b0 = f;
      b1 = f;
    }
  }
  rt_kprintf("BOBO_DISP wave mode=%d frames=%d drive=%d..%d bw_drive=%d..%d\n", mode, frames, f0, f1, b0, b1);
  rt_kprintf("BOBO_DISP wave mode=%d all=%s\n", mode, a);
  rt_kprintf("BOBO_DISP wave mode=%d bw=%s\n", mode, b);
  bobo::mem::free(buf);
}
// 1-bit frame (MSB = leftmost, 1 = white) -> panel-native Gray4 (leftmost pixel in the low nibble, 0 = black).
void expandToGray4(const bobo::display::FrameInfo& m, const bobo::display::FrameInfo& g) {
  for (uint32_t r = 0; r < m.height; ++r) {
    const uint8_t* s = m.pixels + r * m.stride;
    uint8_t* d = g.pixels + r * g.stride;
    for (uint32_t i = 0; i < m.stride; ++i) {
      const uint8_t b = s[i];
      uint32_t w = 0;
      for (int k = 0; k < 8; ++k)
        if (b & (0x80 >> k)) w |= 0xFu << (4 * k);
      memcpy(d + 4 * i, &w, 4);
    }
  }
}

void gcGrey(int n, uint32_t gapMs) {
  using namespace bobo::display;
  RenderLock lock;  // no BoBo screen renders meanwhile
  for (int i = 0; i < n; ++i) {
    const FrameInfo m = frame(Format::Mono1);
    for (int r = 0; r < 8; ++r) m.pixels[r * m.stride] ^= 0xFF;
    const uint32_t r0 = bobo_tps_retried, f0 = bobo_tps_failed, w0 = bobo_tps_wakes;
    uint32_t h0 = 0, e0 = 0;
    epd_panel_hold_counts(&h0, &e0);
    const rt_tick_t t0 = rt_tick_get();
    submit(Waveform::Full, nullptr, 0, true);
    const rt_tick_t t1 = rt_tick_get();
    rt_thread_mdelay(gapMs);
    for (int r = 0; r < 8; ++r) m.pixels[r * m.stride] ^= 0xFF;
    const FrameInfo g = frame(Format::Gray4);
    expandToGray4(m, g);
    const rt_tick_t t2 = rt_tick_get();
    const bool ok = submit(Waveform::Partial, nullptr, 0, true);
    const rt_tick_t t3 = rt_tick_get();
    const auto tl = sifli::lastTimeline();
    const auto st = lastStats();
    uint32_t h1 = 0, e1 = 0;
    epd_panel_hold_counts(&h1, &e1);
    rt_kprintf("BOBO_DISP gcgrey i=%d gc16_ms=%lu grey: submit->visible=%lu submit->scan=%ld frames=%u ok=%d "
               "wakes=%lu retried=%lu failed=%lu hold_hits=%lu hold_ms=%lu gap=%lu\n",
               i, static_cast<unsigned long>(t1 - t0), static_cast<unsigned long>(t3 - t2),
               tl.scanStart ? static_cast<long>(tl.scanStart - t2) : -1L, static_cast<unsigned>(st.frames), ok ? 1 : 0,
               static_cast<unsigned long>(bobo_tps_wakes - w0), static_cast<unsigned long>(bobo_tps_retried - r0),
               static_cast<unsigned long>(bobo_tps_failed - f0), static_cast<unsigned long>(h1 - h0),
               static_cast<unsigned long>(bobo_hold_ms), static_cast<unsigned long>(gapMs));
    rt_thread_mdelay(400);
  }
  frame(Format::Mono1);
}
}  // namespace

namespace bobo::app_sifli {
// U-08 (hal_display_sifli.cpp): which activity draws. The render lock is recursive: the render task, which holds it
// while an activity renders, gets it at once; another task gets it only while no activity is being swapped.
bool currentScreen(unsigned* depth, char* name, unsigned nameSize) {
  RenderLock lock(RenderLock::Mode::Try);
  if (!lock.ownsLock()) return false;
  const std::vector<std::string> names = activityManager.stackNames();  // bottom first, the one in front last
  *depth = static_cast<unsigned>(names.size());
  snprintf(name, nameSize, "%s", names.empty() ? "none" : names.back().c_str());
  return true;
}
}  // namespace bobo::app_sifli

static void bobo_disp(int argc, char** argv) {
  using namespace bobo::app_sifli;
  const char* cmd = argc > 1 ? argv[1] : "";
  const long a = argc > 2 ? atol(argv[2]) : -1, b = argc > 3 ? atol(argv[3]) : -1, c = argc > 4 ? atol(argv[4]) : -1;
  static int savedRefresh = -1;
  if (!strcmp(cmd, "cfg") && argc >= 7) {
    bobo_hold_ms = static_cast<uint32_t>(a);
    bobo_tps_retries = static_cast<uint32_t>(b);
    setFusedPasses(c != 0);
    bobo_copy_fast = atol(argv[5]) != 0;
    setInk4Pages(atol(argv[6]) != 0);
  } else if (!strcmp(cmd, "refresh") && argc > 2 && !strcmp(argv[2], "restore")) {
    if (savedRefresh >= 0) SETTINGS.refreshFrequency = static_cast<uint8_t>(savedRefresh);
    rt_kprintf("BOBO_DISP refresh index restored to %u\n", static_cast<unsigned>(SETTINGS.refreshFrequency));
  } else if (!strcmp(cmd, "hold") && a >= 0) {
    bobo_hold_ms = static_cast<uint32_t>(a);
  } else if (!strcmp(cmd, "tpscfg") && a >= 0) {
    bobo_tps_min_sleep_ms = static_cast<uint32_t>(a);
    if (b >= 0) bobo_tps_retries = static_cast<uint32_t>(b);
    if (c >= 0) bobo_tps_retry_sleep_ms = static_cast<uint32_t>(c);
  } else if (!strcmp(cmd, "fused") && a >= 0) {
    setFusedPasses(a != 0);
  } else if (!strcmp(cmd, "copy") && a >= 0) {
    bobo_copy_fast = a != 0;
  } else if (!strcmp(cmd, "trim")) {
    if (a >= 0) bobo_trim = a != 0;
    static const char* const kSlot[] = {"GC16", "DU", "INIT", "GL16_FAST", "GL16", "TEXT"};
    for (int i = 0; i < 6; ++i) {
      uint32_t f = 0, e = 0;
      epd_panel_trim_info(i, &f, &e);
      rt_kprintf("BOBO_DISP trim %s frames %lu..%lu\n", kSlot[i], static_cast<unsigned long>(f),
                 static_cast<unsigned long>(e ? e - 1 : 0));
    }
  } else if (!strcmp(cmd, "ink4") && a >= 0) {
    setInk4Pages(a != 0);
  } else if (!strcmp(cmd, "ghost") && a >= 0) {
    setGhostClean(a != 0);
  } else if (!strcmp(cmd, "layer") && a >= 0) {
    setLayeredMerge(a != 0);
  } else if (!strcmp(cmd, "layerdu") && a >= 0) {
    setLayerDu(a != 0);
  } else if (!strcmp(cmd, "ovclean") && a >= 0) {
    setOverlayClean(a != 0);
  } else if (!strcmp(cmd, "refresh") && a >= 0) {
    rt_kprintf("BOBO_DISP refresh index %u -> %ld (RAM only)\n", static_cast<unsigned>(SETTINGS.refreshFrequency), a);
    if (savedRefresh < 0) savedRefresh = SETTINGS.refreshFrequency;
    SETTINGS.refreshFrequency = static_cast<uint8_t>(a);
  } else if (!strcmp(cmd, "tps")) {
    const uint32_t gap = a >= 0 ? static_cast<uint32_t>(a) : 0, n = b > 0 ? static_cast<uint32_t>(b) : 10;
    const uint32_t r0 = bobo_tps_retried, f0 = bobo_tps_failed;
    const rt_tick_t t0 = rt_tick_get();
    const int fails = epd_panel_tps_cycle_test(gap, n);
    rt_kprintf("BOBO_DISP tps gap=%lu cycles=%lu failed_wakes=%d retries=%lu (min_sleep=%lu retries=%lu retry_sleep=%lu) "
               "%lu ms\n",
               static_cast<unsigned long>(gap), static_cast<unsigned long>(n), fails,
               static_cast<unsigned long>(bobo_tps_retried - r0), static_cast<unsigned long>(bobo_tps_min_sleep_ms),
               static_cast<unsigned long>(bobo_tps_retries), static_cast<unsigned long>(bobo_tps_retry_sleep_ms),
               static_cast<unsigned long>(rt_tick_get() - t0));
    (void)f0;
  } else if (!strcmp(cmd, "wave")) {
    if (a >= 0) {
      printWave(static_cast<int>(a));
    } else {
      static const int kModes[] = {1, 4, 5, 0, 16};
      for (int m : kModes) printWave(m);
    }
  } else if (!strcmp(cmd, "copytest")) {
    const uint32_t rounds = a > 0 ? static_cast<uint32_t>(a) : 200;
    const rt_tick_t t0 = rt_tick_get();
    const int bad = epd_panel_copy_selftest(rounds, b > 0 ? static_cast<uint32_t>(b) : 12345u);
    rt_kprintf("BOBO_DISP copytest rounds=%lu mismatches=%d (%lu ms)\n", static_cast<unsigned long>(rounds), bad,
               static_cast<unsigned long>(rt_tick_get() - t0));
  } else if (!strcmp(cmd, "crc")) {
    const auto g4 = bobo::display::sifli::peek(bobo::display::Format::Gray4);
    const auto m1 = bobo::display::sifli::peek(bobo::display::Format::Mono1);
    rt_kprintf("BOBO_DISP crc gray4=%08lx mono1=%08lx shown=%s\n",
               static_cast<unsigned long>(g4.pixels ? fnv(g4.pixels, static_cast<size_t>(g4.stride) * g4.height) : 0),
               static_cast<unsigned long>(m1.pixels ? fnv(m1.pixels, static_cast<size_t>(m1.stride) * m1.height) : 0),
               bobo::display::sifli::shownFormat() == bobo::display::Format::Gray4 ? "gray4" : "mono1");
  } else if (!strcmp(cmd, "sysaa")) {
#if BOBO_HAS_SYSTEM_TEXT_AA
    for (int i = 2; i + 1 < argc; i += 2) {
      if (!strcmp(argv[i], "on")) SETTINGS.systemTextAa = atol(argv[i + 1]) != 0 ? 1 : 0;
      if (!strcmp(argv[i], "quick")) SystemTextAa::setQuickMono(atol(argv[i + 1]) != 0);
    }
    const SystemTextAa::Stats st = systemTextAa().stats();
    rt_kprintf("BOBO_DISP sysaa on=%u quick=%d canvas=%d grey=%lu mono=%lu catch_ups=%lu cleans=%lu flattened=%lu "
               "kept=%lu fresh=%lu\n",
               static_cast<unsigned>(SETTINGS.systemTextAa), SystemTextAa::quickMono() ? 1 : 0,
               SystemTextAa::canvasBuffer() ? 1 : 0, static_cast<unsigned long>(st.grey),
               static_cast<unsigned long>(st.mono), static_cast<unsigned long>(st.catchUps),
               static_cast<unsigned long>(st.cleans), static_cast<unsigned long>(st.flattened),
               static_cast<unsigned long>(st.kept), static_cast<unsigned long>(st.fresh));
#else
    rt_kprintf("BOBO_DISP sysaa: not in this snapshot (u6)\n");
#endif
  } else if (!strcmp(cmd, "gcgrey")) {
    gcGrey(a > 0 ? static_cast<int>(a) : 5, b >= 0 ? static_cast<uint32_t>(b) : 60);
    bobo::app_sifli::forceFullNextRefresh();
  } else if (!strcmp(cmd, "last")) {
    const auto s = bobo::display::lastStats();
    rt_kprintf("BOBO_DISP last frames=%u scan_ms=%lu frame_us=%lu prepare_ms=%lu poweron_ms=%lu poweroff_ms=%lu "
               "total_ms=%lu drv=%s\n",
               static_cast<unsigned>(s.frames), static_cast<unsigned long>(s.scanMs),
               static_cast<unsigned long>(s.framePeriodUs), static_cast<unsigned long>(s.prepareMs),
               static_cast<unsigned long>(s.powerOnMs), static_cast<unsigned long>(s.powerOffMs),
               static_cast<unsigned long>(s.totalMs), bobo::display::sifli::lastDriverMode());
  }
  uint32_t hits = 0, expired = 0;
  epd_panel_hold_counts(&hits, &expired);
  rt_kprintf("BOBO_DISP hold_ms=%lu holding=%d hold_hits=%lu hold_expired=%lu tps: wakes=%lu retried=%lu failed=%lu "
             "min_sleep=%lu retries=%lu retry_sleep=%lu | fused=%d copy_fast=%d ink4=%d trim=%d refresh_idx=%u "
             "ghost=%d\n",
             static_cast<unsigned long>(bobo_hold_ms), epd_panel_holding() ? 1 : 0, static_cast<unsigned long>(hits),
             static_cast<unsigned long>(expired), static_cast<unsigned long>(bobo_tps_wakes),
             static_cast<unsigned long>(bobo_tps_retried), static_cast<unsigned long>(bobo_tps_failed),
             static_cast<unsigned long>(bobo_tps_min_sleep_ms), static_cast<unsigned long>(bobo_tps_retries),
             static_cast<unsigned long>(bobo_tps_retry_sleep_ms), fusedPasses() ? 1 : 0, bobo_copy_fast ? 1 : 0,
             ink4Pages() ? 1 : 0, bobo_trim ? 1 : 0, static_cast<unsigned>(SETTINGS.refreshFrequency),
             ghostClean() ? 1 : 0);
  char dirty[128];
  overlayDirty(dirty, sizeof(dirty));
  rt_kprintf("BOBO_DISP layer=%d layerdu=%d ovclean=%d dirty=%s\n", layeredMerge() ? 1 : 0, layerDu() ? 1 : 0,
             overlayClean() ? 1 : 0, dirty);
}
MSH_CMD_EXPORT(bobo_disp, SF-DISP display switches: hold/tpscfg/tps/wave/fused/copy/ink4/ghost/layer/ovclean/refresh/crc/sysaa);
