// bobo-sifli ANIM: fast black/white animation on the E0470A03 (components/DisplayAnim.h of the shared tree, defined
// here; the driver side is the pipelined DU of reference57/epd_e0470a03.c, epd_panel_anim_*). A presented picture's
// changed pixels start on the next scan frame (11.7 ms), each in a slot of its own, while earlier ones still land
// (DU: ~20 frames): the panel takes a new picture every frame instead of one per DU.
//
// Console (measurements): bobo_anim stat | pulse <frames> | ball [s] [fps] | bars [s] [fps] | slide [fps]
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <Logging.h>
#include <bobo/mem.h>
#include <bobo/power.h>
#include <bobo/time.h>
#include <finsh.h>
#include <rtthread.h>

#include <cstdlib>
#include <cstring>
#include <optional>

#include "CrossPointSettings.h"
#include "activities/Activity.h"
#include "activities/ActivityManager.h"
#include "activities/RenderLock.h"
#include "components/DisplayAnim.h"
#include "power_sifli.h"
#include "sifli_hal.h"

extern "C" {
#include "epd_panel_stats.h"
}

extern GfxRenderer renderer;  // app/bobo_app_sifli.cpp

namespace {
bool g_on = false;
uint32_t g_presented = 0, g_dropped = 0, g_beginMs = 0, g_worstMs = 0, g_sumMs = 0, g_waitMs = 0;
// T0 while an animation owns the panel: the HCPU at 240 MHz before the rails come up and until they are handed
// back. The PTM timing of every scan frame is computed from HCLK at power-up (epd_e0470a03_timing_prepare); a run-
// mode change in the middle (超省电模式's 48 MHz, or a tap raising it again) would break the scan.
std::optional<bobo::power::Constraint> g_power;
}  // namespace

namespace displayanim {

bool supported() { return true; }

bool available() {
  return SETTINGS.systemAnimations != 0 && !display.isInverted() && !bobo::app_sifli::powerLocked();
}

bool begin(const GfxRenderer& r) {
  if (g_on || !r.getFrameBuffer()) return false;
  r.flattenUiInk();  // system text AA keeps its black text in a canvas: into the frame
  display.waitRefreshComplete();  // the request in flight has been scanned
  g_power.emplace("anim");
  const uint32_t t0 = bobo::time::millis();
  // A request that just ended still finishes in the driver's thread (a few ms): wait for it, never for a power-down.
  for (int i = 0; i < 300; ++i) {
    const int rc = epd_panel_anim_begin(r.getFrameBuffer(), HalDisplay::DISPLAY_WIDTH_BYTES);
    if (rc == RT_EOK) {
      g_on = true;
      g_presented = g_dropped = g_worstMs = g_sumMs = 0;
      g_beginMs = bobo::time::millis();
      g_waitMs = g_beginMs - t0;
      return true;
    }
    if (rc != -RT_EBUSY) {
      LOG_ERR("ANIM", "begin failed: %d", rc);
      g_power.reset();
      return false;
    }
    rt_thread_mdelay(5);
  }
  LOG_ERR("ANIM", "begin: the panel stayed busy");
  g_power.reset();
  return false;
}

bool present(const GfxRenderer& r) {
  if (!g_on) return false;
  r.flattenUiInk();
  const uint32_t t0 = bobo::time::millis();
  const int n = epd_panel_anim_frame(r.getFrameBuffer(), HalDisplay::DISPLAY_WIDTH_BYTES);
  const uint32_t ms = bobo::time::millis() - t0;
  g_sumMs += ms;
  if (ms > g_worstMs) g_worstMs = ms;
  if (n < 0) {
    ++g_dropped;
    return false;
  }
  ++g_presented;
  return true;
}

void end() {
  if (!g_on) return;
  const uint32_t t0 = bobo::time::millis();
  const int rc = epd_panel_anim_end();
  g_on = false;
  g_power.reset();
  // The glass changed behind the backend's copies: the next refresh takes the whole frame (the driver itself only
  // drives the pixels whose target differs from what is on the glass).
  bobo::display::sifli::forceWholeNext();
  bobo::display::sifli::markGray4ShadowStale();
  // ... and above it, GfxRenderer skips a UI frame whose CRC is the last one shown (displayBuffer): a caller that
  // puts the frame from before the animation back (the console demos) would otherwise never get its greys again.
  renderer.beginUiFrame(false);
  epd_panel_anim_stats_t s;
  epd_panel_anim_stats(&s);
  rt_kprintf("BOBO_ANIM end rc=%d begin_wait_ms=%lu pictures=%lu dropped=%lu present_ms avg=%lu worst=%lu "
             "scan_frames=%lu (%lu ms) transition=%lu frames, pixels=%lu, settle_ms=%lu\n",
             rc, static_cast<unsigned long>(g_waitMs), static_cast<unsigned long>(g_presented),
             static_cast<unsigned long>(g_dropped),
             static_cast<unsigned long>(g_presented + g_dropped ? g_sumMs / (g_presented + g_dropped) : 0),
             static_cast<unsigned long>(g_worstMs), static_cast<unsigned long>(s.last_frames),
             static_cast<unsigned long>(bobo::time::millis() - g_beginMs), static_cast<unsigned long>(s.len),
             static_cast<unsigned long>(s.pixels), static_cast<unsigned long>(bobo::time::millis() - t0));
}

}  // namespace displayanim

// ---- console demos (run on the UI loop) ------------------------------------------------------------------------
namespace {
enum Demo : int { kNone = 0, kBall, kBars, kSlide };
volatile int g_demo = kNone;
volatile uint32_t g_seconds = 4, g_fps = 30;

// Frame pacing: returns false once the demo's time is up.
struct Pacer {
  uint32_t start, period, due;
  explicit Pacer(uint32_t fps) : start(bobo::time::millis()), period(fps ? 1000u / fps : 33u), due(start) {}
  void wait() {
    due += period;
    const uint32_t now = bobo::time::millis();
    if (due > now) rt_thread_mdelay(due - now);
  }
};

void runDemo(const int demo) {
  RenderLock lock;
  const auto savedOri = renderer.getOrientation();
  renderer.setOrientation(GfxRenderer::Orientation::Portrait);
  uint8_t* frame = renderer.getFrameBuffer();
  const size_t bytes = renderer.getBufferSize();
  auto* saved = static_cast<uint8_t*>(bobo::mem::alloc(bytes, bobo::mem::Psram));
  if (!saved || !frame) {
    bobo::mem::free(saved);
    renderer.setOrientation(savedOri);
    rt_kprintf("BOBO_ANIM demo: no memory\n");
    return;
  }
  memcpy(saved, frame, bytes);
  if (!displayanim::begin(renderer)) {
    bobo::mem::free(saved);
    renderer.setOrientation(savedOri);
    rt_kprintf("BOBO_ANIM demo: begin failed\n");
    return;
  }
  const int w = renderer.getScreenWidth(), h = renderer.getScreenHeight();
  Pacer pace(g_fps);
  const uint32_t until = pace.start + g_seconds * 1000u;
  if (demo == kBall) {
    // A disc bouncing around the screen over the page.
    const int d = 120;
    int x = 40, y = 80, vx = 23, vy = 31;
    while (bobo::time::millis() < until) {
      memcpy(frame, saved, bytes);
      renderer.fillRoundedRect(x, y, d, d, d / 2, Color::Black);
      displayanim::present(renderer);
      x += vx;
      y += vy;
      if (x < 0 || x + d > w) vx = -vx, x += 2 * vx;
      if (y < 0 || y + d > h) vy = -vy, y += 2 * vy;
      pace.wait();
    }
  } else if (demo == kBars) {
    // A progress bar filling and a spinner of 12 dots turning, on a white card.
    const int cardX = 60, cardY = h / 2 - 150, cardW = w - 120, cardH = 300;
    uint32_t i = 0;
    while (bobo::time::millis() < until) {
      memcpy(frame, saved, bytes);
      renderer.fillRoundedRect(cardX, cardY, cardW, cardH, 24, Color::Black);
      renderer.fillRoundedRect(cardX + 4, cardY + 4, cardW - 8, cardH - 8, 20, Color::White);
      const uint32_t elapsed = bobo::time::millis() - pace.start;
      const int barW = cardW - 80;
      const int fill = static_cast<int>(static_cast<uint64_t>(barW) * elapsed / (g_seconds * 1000u));
      renderer.fillRoundedRect(cardX + 40, cardY + 200, barW, 28, 14, Color::Black);
      renderer.fillRoundedRect(cardX + 43, cardY + 203, barW - 6, 22, 11, Color::White);
      if (fill > 6) renderer.fillRoundedRect(cardX + 43, cardY + 203, fill - 6, 22, 11, Color::Black);
      static const int dx[12] = {0, 30, 52, 60, 52, 30, 0, -30, -52, -60, -52, -30};
      static const int dy[12] = {-60, -52, -30, 0, 30, 52, 60, 52, 30, 0, -30, -52};
      const int cx = cardX + cardW / 2, cy = cardY + 100;
      for (int k = 0; k < 12; ++k) {
        const int age = static_cast<int>((i + 12 - k) % 12);  // the newest dot biggest
        const int r = age < 4 ? 14 - age * 3 : 0;
        if (r > 0) renderer.fillRoundedRect(cx + dx[k] - r, cy + dy[k] - r, 2 * r, 2 * r, r, Color::Black);
      }
      ++i;
      displayanim::present(renderer);
      pace.wait();
    }
  } else if (demo == kSlide) {
    // A sheet (the top 60 % of the page inverted) sliding down and back up, as the control center would.
    const int sheetH = h * 6 / 10 / 8 * 8;
    for (int pass = 0; pass < 2; ++pass) {
      const bool down = pass == 0;
      for (int k = 1; k <= 10; ++k) {
        const int t = displayanim::easeOut(k, 10);
        const int vis = sheetH * (down ? t : 1000 - t) / 1000;
        memcpy(frame, saved, bytes);
        renderer.fillRect(0, 0, w, vis, true);
        if (vis > 8) renderer.fillRoundedRect(w / 2 - 40, vis - 20, 80, 8, 4, Color::White);
        displayanim::present(renderer);
        pace.wait();
      }
    }
  }
  memcpy(frame, saved, bytes);  // the page back
  displayanim::present(renderer);
  displayanim::end();
  bobo::mem::free(saved);
  renderer.setOrientation(savedOri);
  activityManager.requestUpdate(true);  // a normal repaint: greys and the screen's own state
}
}  // namespace

void bobo_anim_poll_ui() {
  const int demo = g_demo;
  if (demo == kNone) return;
  g_demo = kNone;
  runDemo(demo);
}

static void bobo_anim(int argc, char** argv) {
  if (argc < 2 || !strcmp(argv[1], "stat")) {
    epd_panel_anim_stats_t s;
    epd_panel_anim_stats(&s);
    rt_kprintf("BOBO_ANIM active=%d frame=%lu transition=%lu frames pulse=%lu commits=%lu pixels=%lu busy=%lu "
               "last_scan_frames=%lu total_scan_frames=%lu setting=%u\n",
               s.active ? 1 : 0, static_cast<unsigned long>(s.frame), static_cast<unsigned long>(s.len),
               static_cast<unsigned long>(bobo_anim_pulse), static_cast<unsigned long>(s.commits),
               static_cast<unsigned long>(s.pixels), static_cast<unsigned long>(s.busy),
               static_cast<unsigned long>(s.last_frames), static_cast<unsigned long>(s.total_frames),
               static_cast<unsigned>(SETTINGS.systemAnimations));
    return;
  }
  if (!strcmp(argv[1], "pulse")) {
    bobo_anim_pulse = argc > 2 ? static_cast<uint32_t>(strtoul(argv[2], nullptr, 10)) : 0;
    rt_kprintf("BOBO_ANIM pulse=%lu (0 = the whole DU)\n", static_cast<unsigned long>(bobo_anim_pulse));
    return;
  }
  const int demo = !strcmp(argv[1], "ball") ? kBall : !strcmp(argv[1], "bars") ? kBars
                   : !strcmp(argv[1], "slide")                                 ? kSlide
                                                                               : kNone;
  if (demo == kNone) {
    rt_kprintf("usage: bobo_anim stat | pulse <frames> | ball [s] [fps] | bars [s] [fps] | slide [fps]\n");
    return;
  }
  if (demo == kSlide) {
    g_fps = argc > 2 ? static_cast<uint32_t>(strtoul(argv[2], nullptr, 10)) : 30;
  } else {
    g_seconds = argc > 2 ? static_cast<uint32_t>(strtoul(argv[2], nullptr, 10)) : 4;
    g_fps = argc > 3 ? static_cast<uint32_t>(strtoul(argv[3], nullptr, 10)) : 30;
  }
  if (!g_fps || g_fps > 85) g_fps = 30;
  if (!g_seconds || g_seconds > 30) g_seconds = 4;
  g_demo = demo;
  rt_kprintf("BOBO_ANIM demo %s queued (%lu s, %lu fps)\n", argv[1], static_cast<unsigned long>(g_seconds),
             static_cast<unsigned long>(g_fps));
}
MSH_CMD_EXPORT(bobo_anim, fast black/white animation: stat | pulse <n> | ball [s] [fps] | bars [s] [fps] | slide);
