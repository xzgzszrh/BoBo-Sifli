// SF-INPUT (U13): the official SiFli firmware's full-screen edge gestures on BoBo SiFli, with its release hint.
// Logic: app/edge_nav.h (official ui_nav_gesture.c zones and distances).
//
//   left / right 20 px strip, drag inwards 64 px  -> Back      (the hint: BoBo's header-back arrow in a white disc,
//   bottom 24 px strip, drag up 72 px             -> Home       24 px in from that edge / a house, 108 px up)
// The hint appears once the drag is far enough ("armed") and goes away when the finger comes back; release while
// armed runs the action. BoBo's own meaning is kept: the action is BoBo's canonical left-edge / bottom-edge swipe
// (MappedInputManager::injectSwipe), so every screen handles Back / Home exactly as for its own gestures.
// Not on: Home (nothing to go back to), the lock, boot / power-off / USB drive / onboarding / capsule screens; the
// reader keeps its side strips for page turns (BoBo: ReaderUtils::handleBackNavigation) - `bobo_nav reader on`
// gives it the official side Back too; light / native apps keep the right strip (their own swipes).
// The page never sees a claimed contact (bobo::input::sifli::claimTouchContact). The hint goes straight to the glass
// (hal/sifli/display_overlay.h: DU of the 60 px box only, BoBo's frame untouched) from the UI loop - no page redraw.
#include "edge_nav_sifli.h"

#include <GfxRenderer.h>
#include <Logging.h>
#include <bobo/input.h>
#include <bobo/mem.h>
#include <bobo/os.h>
#include <finsh.h>
#include <rtthread.h>

#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>

#include "MappedInputManager.h"
#include "activities/Activity.h"  // before ActivityManager.h (its unique_ptr<Activity> members)
#include "activities/ActivityManager.h"
#include "activities/RenderLock.h"
#include "components/icons/headerIcons.h"
#include "display_overlay.h"
#include "edge_nav.h"
#include "power_sifli.h"

extern GfxRenderer renderer;

namespace bobo::app_sifli {
namespace {

namespace in = bobo::input;
using nav::Action;

constexpr int kNativeW = 1216, kNativeH = 684;  // touch / Mono1 frame coordinates (hal/sifli/input.cpp)
constexpr int kHint = 60;

nav::Recognizer g_rec;
volatile bool g_enabled = true;
bool g_readerSides = false;
bool g_trace = true;
bool g_claimed = false;
volatile Action g_run = Action::None;
Action g_shown = Action::None;  // what the hint on the glass says
uint32_t g_armedAt = 0;         // the move that armed (ms)
uint32_t g_backs = 0, g_homes = 0, g_cancels = 0, g_hints = 0, g_lockMisses = 0;
uint32_t g_lastHintCallMs = 0, g_lastArmToCallMs = 0;
// The hint pictures, in PSRAM (internal SRAM has no room: HCPU RAM headroom is ~7 KB): logical (renderHint) and as
// last drawn in native orientation (bobo_nav dump).
constexpr int kNativeCap = (kHint + 8) * (kHint + 8);
uint8_t* g_ink = nullptr;   // kNativeCap
uint8_t* g_mask = nullptr;  // kNativeCap
uint8_t* g_lInk = nullptr;  // kHint * kHint
uint8_t* g_lMask = nullptr;
int g_nx = 0, g_ny = 0, g_nw = 0, g_nh = 0;

bool buffers() {
  if (g_ink) return true;
  auto* p = static_cast<uint8_t*>(bobo::mem::alloc(2 * kNativeCap + 2 * kHint * kHint, bobo::mem::Psram));
  if (!p) return false;
  g_ink = p;
  g_mask = p + kNativeCap;
  g_lInk = p + 2 * kNativeCap;
  g_lMask = g_lInk + kHint * kHint;
  return true;
}

void toLogical(int nx, int ny, int& x, int& y) {
  renderer.tapToLogical(static_cast<float>(nx) / (kNativeW - 1), static_cast<float>(ny) / (kNativeH - 1), x, y);
}

// logical -> native through the inverse of tapToLogical (a rotation / mirror of the panel)
void toNative(int lx, int ly, int& nx, int& ny) {
  int ax, ay, bx, by, cx, cy;
  renderer.tapToLogical(0.0f, 0.0f, ax, ay);
  renderer.tapToLogical(1.0f, 0.0f, bx, by);
  renderer.tapToLogical(0.0f, 1.0f, cx, cy);
  const double m00 = bx - ax, m01 = cx - ax, m10 = by - ay, m11 = cy - ay, det = m00 * m11 - m01 * m10;
  if (det == 0) {
    nx = ny = 0;
    return;
  }
  const double u = (m11 * (lx - ax) - m01 * (ly - ay)) / det, v = (-m10 * (lx - ax) + m00 * (ly - ay)) / det;
  nx = static_cast<int>(u * (kNativeW - 1) + 0.5);
  ny = static_cast<int>(v * (kNativeH - 1) + 0.5);
}

nav::Allow allowHere() {
  nav::Allow a;
  if (powerLocked() || activityManager.isHomeVisible()) {
    a.left = a.right = a.home = false;
    return a;
  }
  const auto names = activityManager.stackNames();
  const std::string top = names.empty() ? std::string() : names.back();
  static const char* const kNone[] = {"Sleep",       "Boot",     "PowerOff", "UsbDrive",   "Onboarding",
                                      "CapsuleRecord", "Moment", "Pet",      "SystemFont", "ButtonRemap"};
  for (const char* n : kNone)
    if (top == n) {
      a.left = a.right = a.home = false;
      return a;
    }
  if (activityManager.isReaderActivity() && !g_readerSides) a.left = a.right = false;
  if (top == "LuaApp" || top == "ElfApp") a.right = false;  // the left strip is inside their own 5 % Back band
  return a;
}

void observe(const in::Event& e) {
  if (!g_enabled) return;
  int x = 0, y = 0;
  toLogical(e.x, e.y, x, y);
  if (e.action == in::Action::Down) {
    g_claimed = false;
    if (g_rec.down(x, y, renderer.getScreenWidth(), renderer.getScreenHeight(), allowHere()) && g_trace)
      rt_kprintf("BOBO_NAV down edge=%s x=%d y=%d t=%lu%s\n", nav::edgeName(g_rec.edge()), x, y,
                 static_cast<unsigned long>(e.tMs), (e.flags & in::kInjected) ? " injected" : "");
    return;
  }
  if (!g_rec.tracking()) return;
  if (e.action == in::Action::Move) {
    const Action before = g_rec.preview();
    g_rec.move(x, y);
    if (!g_rec.tracking()) {
      if (g_trace) rt_kprintf("BOBO_NAV cancel (across the edge first) x=%d y=%d\n", x, y);
      return;
    }
    if (g_rec.claimed() && !g_claimed) {
      g_claimed = true;
      in::sifli::claimTouchContact();
      if (g_trace) rt_kprintf("BOBO_NAV claim x=%d y=%d t=%lu\n", x, y, static_cast<unsigned long>(e.tMs));
    }
    if (g_rec.preview() != before) {
      if (g_rec.preview() != Action::None) g_armedAt = bobo::os::now_ms();
      if (g_trace)
        rt_kprintf("BOBO_NAV preview %s x=%d y=%d t=%lu\n", nav::actionName(g_rec.preview()), x, y,
                   static_cast<unsigned long>(e.tMs));
    }
    return;
  }
  if (e.action == in::Action::Up) {
    const bool wasClaimed = g_claimed || g_rec.claimed();
    const Action a = g_rec.up(x, y);
    if (wasClaimed && !g_claimed) in::sifli::claimTouchContact();
    g_claimed = false;
    if (a != Action::None) {
      g_run = a;
    } else if (wasClaimed) {
      ++g_cancels;
    }
    if (g_trace && wasClaimed)
      rt_kprintf("BOBO_NAV release -> %s x=%d y=%d t=%lu\n", nav::actionName(a), x, y, static_cast<unsigned long>(e.tMs));
  }
}

// The hint for `want` straight onto the glass (or off it). False: the render lock was busy, try next pass.
bool showHint(Action want) {
  RenderLock lock(RenderLock::Mode::Try);
  if (!lock.ownsLock()) return false;
  const uint32_t t0 = bobo::os::now_ms();
  if (want == Action::None) {
    bobo::display::sifli::overlayHide();
    g_shown = Action::None;
    return true;
  }
  if (!buffers()) return true;
  uint8_t* ink = g_lInk;
  uint8_t* mask = g_lMask;
  nav::renderHint(kHint, want == Action::Back ? icon_header_back_40.bits : nullptr, want == Action::Home, ink, mask);
  const nav::Box b = g_rec.hint();
  int x0, y0, x1, y1;
  toNative(b.x, b.y, x0, y0);
  toNative(b.x + b.w - 1, b.y + b.h - 1, x1, y1);
  if (x0 > x1) std::swap(x0, x1);
  if (y0 > y1) std::swap(y0, y1);
  const int w = x1 - x0 + 1, h = y1 - y0 + 1;
  if (w <= 0 || h <= 0 || w * h > kNativeCap) return true;
  for (int j = 0; j < h; ++j)
    for (int i = 0; i < w; ++i) {
      int lx = 0, ly = 0;
      toLogical(x0 + i, y0 + j, lx, ly);
      const int u = lx - b.x, v = ly - b.y;
      const bool inside = u >= 0 && v >= 0 && u < kHint && v < kHint;
      g_mask[j * w + i] = inside ? mask[v * kHint + u] : 0;
      g_ink[j * w + i] = inside ? ink[v * kHint + u] : 0;
    }
  g_nx = x0, g_ny = y0, g_nw = w, g_nh = h;
  bobo::display::sifli::overlayShow(x0, y0, w, h, g_ink, g_mask);
  g_shown = want;
  ++g_hints;
  g_lastHintCallMs = bobo::os::now_ms() - t0;
  g_lastArmToCallMs = g_armedAt ? bobo::os::now_ms() - g_armedAt : 0;
  if (g_trace)
    rt_kprintf("BOBO_NAV hint %s on the glass: arm->submit %lu ms (draw+queue %lu ms) native %d,%d %dx%d\n",
               nav::actionName(want), static_cast<unsigned long>(g_lastArmToCallMs),
               static_cast<unsigned long>(g_lastHintCallMs), x0, y0, w, h);
  return true;
}

void inject(Action a) {
  const int w = renderer.getScreenWidth(), h = renderer.getScreenHeight();
  // The reader takes a left-edge swipe as a page turn (ReaderUtils::handleBackNavigation): its side Back (only with
  // `bobo_nav reader on`) leaves the book the way its Back does - home.
  if (a == Action::Back && activityManager.isReaderActivity()) {
    ++g_backs;
    MappedInputManager::injectSwipe(w / 2, h - 4, w / 2, h - 4 - h * 3 / 10);
    if (g_trace) rt_kprintf("BOBO_NAV run back (reader: leaves the book)\n");
    return;
  }
  if (a == Action::Back) {
    ++g_backs;
    MappedInputManager::injectSwipe(4, h / 2, 4 + w * 3 / 10, h / 2);  // BoBo's left-edge Back swipe
  } else if (a == Action::Home) {
    ++g_homes;
    MappedInputManager::injectSwipe(w / 2, h - 4, w / 2, h - 4 - h * 3 / 10);  // BoBo's bottom-edge Home swipe
  }
  if (g_trace) rt_kprintf("BOBO_NAV run %s\n", nav::actionName(a));
}

// ---- console test drags (bobo_nav swipe ...): real-shaped touch events through the input queue -------------------
struct Drag {
  int edge;  // 0 left, 1 right, 2 bottom
  int dist, ms, back;
};
void dragThread(void* p) {
  const Drag d = *static_cast<Drag*>(p);
  delete static_cast<Drag*>(p);
  const int w = renderer.getScreenWidth(), h = renderer.getScreenHeight();
  const int sx = d.edge == 0 ? 8 : d.edge == 1 ? w - 9 : w / 2, sy = d.edge == 2 ? h - 8 : h / 2;
  const int fx = d.edge == 0 ? 1 : d.edge == 1 ? -1 : 0, fy = d.edge == 2 ? -1 : 0;
  const int steps = d.ms / 16 > 2 ? d.ms / 16 : 2;
  auto post = [](in::Action a, int lx, int ly) {
    int nx = 0, ny = 0;
    toNative(lx, ly, nx, ny);
    in::Event e;
    e.kind = in::Kind::Touch;
    e.action = a;
    e.x = static_cast<int16_t>(nx);
    e.y = static_cast<int16_t>(ny);
    in::post(e);
  };
  post(in::Action::Down, sx, sy);
  for (int i = 1; i <= steps; ++i) {
    rt_thread_mdelay(16);
    int k = d.dist * i / steps;
    if (d.back && i > steps / 2) k = d.dist * (steps - i) / steps + d.dist / 4;  // out and back under the distance
    post(in::Action::Move, sx + fx * k, sy + fy * k);
  }
  rt_thread_mdelay(16);
  const int k = d.back ? d.dist / 4 : d.dist;
  post(in::Action::Up, sx + fx * k, sy + fy * k);
}

}  // namespace

void edgeNavBegin() { in::sifli::setTouchObserver(observe); }

void edgeNavService() {
  const Action want = g_rec.tracking() ? g_rec.preview() : Action::None;
  if (want != g_shown) showHint(want);
  const Action run = g_run;
  if (run != Action::None && g_shown == Action::None) {
    g_run = Action::None;
    inject(run);
  }
}

}  // namespace bobo::app_sifli

static void bobo_nav(int argc, char** argv) {
  using namespace bobo::app_sifli;
  const char* c = argc > 1 ? argv[1] : "stat";
  if (!strcmp(c, "on") || !strcmp(c, "off")) {
    g_enabled = !strcmp(c, "on");
  } else if (!strcmp(c, "reader") && argc > 2) {
    g_readerSides = !strcmp(argv[2], "on");
  } else if (!strcmp(c, "trace") && argc > 2) {
    g_trace = !strcmp(argv[2], "on");
  } else if (!strcmp(c, "swipe") && argc > 2) {
    auto* d = new Drag{!strcmp(argv[2], "right") ? 1 : !strcmp(argv[2], "bottom") ? 2 : 0,
                       argc > 3 ? atoi(argv[3]) : 120, argc > 4 ? atoi(argv[4]) : 400,
                       argc > 5 && !strcmp(argv[5], "cancel") ? 1 : 0};
    rt_kprintf("BOBO_NAV test drag %s dist=%d ms=%d%s\n", argv[2], d->dist, d->ms, d->back ? " out-and-back" : "");
    rt_thread_t th = rt_thread_create("bobo_nav", dragThread, d, 2048, 12, 10);
    if (th)
      rt_thread_startup(th);
    else
      delete d;
    return;
  } else if (!strcmp(c, "dump")) {
    if (!g_ink) return;
    rt_kprintf("BOBO_NAV hint native %d,%d %dx%d ('#' black, '.' white, ' ' page)\n", g_nx, g_ny, g_nw, g_nh);
    char line[kHint + 8];
    for (int j = 0; j < g_nh && j < kHint + 4; ++j) {
      int n = 0;
      for (int i = 0; i < g_nw && n < kHint + 4; ++i)
        line[n++] = !g_mask[j * g_nw + i] ? ' ' : g_ink[j * g_nw + i] ? '#' : '.';
      line[n] = 0;
      rt_kprintf("BOBO_NAV |%s|\n", line);
    }
    return;
  }
  const auto o = bobo::display::sifli::overlayStats();
  rt_kprintf("BOBO_NAV enabled=%d reader_sides=%d trace=%d backs=%lu homes=%lu cancels=%lu hints=%lu "
             "last_arm->submit=%lu ms overlay shows=%lu hides=%lu last_px=%lu grey=%d visible=%d\n",
             g_enabled ? 1 : 0, g_readerSides ? 1 : 0, g_trace ? 1 : 0, static_cast<unsigned long>(g_backs),
             static_cast<unsigned long>(g_homes), static_cast<unsigned long>(g_cancels),
             static_cast<unsigned long>(g_hints), static_cast<unsigned long>(g_lastArmToCallMs),
             static_cast<unsigned long>(o.shows), static_cast<unsigned long>(o.hides),
             static_cast<unsigned long>(o.lastPixels), o.grey ? 1 : 0,
             bobo::display::sifli::overlayVisible() ? 1 : 0);
  rt_kprintf("BOBO_NAV grey_band=%lu B grey_alloc_fails=%lu\n", static_cast<unsigned long>(o.greyBandBytes),
             static_cast<unsigned long>(o.greyAllocFails));
}
MSH_CMD_EXPORT(bobo_nav, edge gestures: bobo_nav [stat] | on|off | reader on|off | trace on|off | swipe left|right|bottom [dist] [ms] [cancel] | dump);
