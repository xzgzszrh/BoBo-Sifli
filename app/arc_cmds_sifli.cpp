// ARC-MENU: console input for testing the thumb-arc quick menu on
// the board - synthetic raw events through bobo::input::post(), the queue the touch/key drivers fill, so the event
// layer (EventFrame + TouchClassifier) and ActivityManager classify them exactly like real ones. Coordinates are
// portrait screen points (684 x 1216), sent in the panel-native frame the touch driver reports in (the same mapping
// as src/shell.cpp postTouch).
//   bobo_arc right|left [r_frac=0.80] [a0=8] [a1=65] [ms=350] [steps=10]
//       a thumb arc around the bottom corner on that side: radius r_frac x 684, from a0 degrees (0 = straight up
//       the side edge) to a1 (90 = along the bottom edge), `steps` moves over `ms`
//   bobo_line x0 y0 x1 y1 [ms=300] [steps=8]      a straight swipe
//   bobo_chord [gap_ms=40] [hold_ms=150] [up|down = the first key]   Up + Down together
//   bobo_keyhold up|down <ms>                      one key held for <ms>
#include <bobo/input.h>
#include <bobo/os.h>
#include <rtthread.h>

#include <cmath>
#include <cstdlib>
#include <cstring>

namespace {
constexpr int kW = 684, kH = 1216;  // portrait points (bobo::shell::kPortraitW / H)

int clampi(const int v, const int lo, const int hi) { return v < lo ? lo : v > hi ? hi : v; }

void touch(const bobo::input::Action a, int px, int py) {
  px = clampi(px, 0, kW - 1);
  py = clampi(py, 0, kH - 1);
  bobo::input::Event e;
  e.kind = bobo::input::Kind::Touch;
  e.action = a;
  e.x = static_cast<int16_t>(py);
  e.y = static_cast<int16_t>(kW - 1 - px);
  bobo::input::post(e);
}

void key(const bobo::input::Action a, const uint8_t code) {
  bobo::input::Event e;
  e.kind = bobo::input::Kind::Key;
  e.code = code;
  e.action = a;
  bobo::input::post(e);
}

// A path of `steps` + 1 points at(t, &x, &y), t = 0..1, over `ms`.
template <typename F>
void path(F&& at, const int ms, int steps) {
  steps = clampi(steps, 1, 64);
  int x = 0, y = 0;
  at(0.0f, &x, &y);
  touch(bobo::input::Action::Down, x, y);
  const uint32_t t0 = bobo::os::now_ms();
  for (int i = 1; i <= steps; ++i) {
    const int due = ms * i / steps;
    const int wait = due - static_cast<int>(bobo::os::now_ms() - t0);
    if (wait > 0) bobo::os::sleep_ms(static_cast<uint32_t>(wait));
    at(static_cast<float>(i) / steps, &x, &y);
    touch(i == steps ? bobo::input::Action::Up : bobo::input::Action::Move, x, y);
  }
  const uint32_t t1 = bobo::os::now_ms();
  rt_kprintf("ARC_INJECT up at %lu ms (path %lu ms)\n", static_cast<unsigned long>(t1),
             static_cast<unsigned long>(t1 - t0));
}
}  // namespace

static void bobo_arc(int argc, char** argv) {
  if (argc < 2 || (strcmp(argv[1], "right") && strcmp(argv[1], "left"))) {
    rt_kprintf("usage: bobo_arc right|left [r_frac=0.80] [a0=8] [a1=65] [ms=350] [steps=10]\n");
    return;
  }
  const bool left = !strcmp(argv[1], "left");
  const float r = (argc > 2 ? static_cast<float>(atof(argv[2])) : 0.80f) * kW;
  const float a0 = argc > 3 ? static_cast<float>(atof(argv[3])) : 8.0f;
  const float a1 = argc > 4 ? static_cast<float>(atof(argv[4])) : 65.0f;
  const int ms = argc > 5 ? atoi(argv[5]) : 350;
  const int steps = argc > 6 ? atoi(argv[6]) : 10;
  const float px = left ? 0.0f : static_cast<float>(kW), side = left ? 1.0f : -1.0f, k = 3.14159265f / 180.0f;
  path(
      [&](const float t, int* x, int* y) {
        const float a = (a0 + (a1 - a0) * t) * k;
        *x = static_cast<int>(std::lround(px + side * r * std::sin(a)));
        *y = static_cast<int>(std::lround(kH - r * std::cos(a)));
      },
      ms, steps);
}
MSH_CMD_EXPORT(bobo_arc, ARC-MENU test: thumb arc right|left [r_frac a0 a1 ms steps]);

static void bobo_line(int argc, char** argv) {
  if (argc < 5) {
    rt_kprintf("usage: bobo_line x0 y0 x1 y1 [ms=300] [steps=8]\n");
    return;
  }
  const int x0 = atoi(argv[1]), y0 = atoi(argv[2]), x1 = atoi(argv[3]), y1 = atoi(argv[4]);
  const int ms = argc > 5 ? atoi(argv[5]) : 300, steps = argc > 6 ? atoi(argv[6]) : 8;
  path(
      [&](const float t, int* x, int* y) {
        *x = static_cast<int>(std::lround(x0 + (x1 - x0) * t));
        *y = static_cast<int>(std::lround(y0 + (y1 - y0) * t));
      },
      ms, steps);
}
MSH_CMD_EXPORT(bobo_line, ARC-MENU test: straight swipe x0 y0 x1 y1 [ms steps]);

static void bobo_chord(int argc, char** argv) {
  using bobo::input::Action;
  const int gap = argc > 1 ? atoi(argv[1]) : 40, hold = argc > 2 ? atoi(argv[2]) : 150;
  const bool downFirst = argc > 3 && !strcmp(argv[3], "down");
  const uint8_t first = downFirst ? bobo::input::BTN_DOWN : bobo::input::BTN_UP;
  const uint8_t second = downFirst ? bobo::input::BTN_UP : bobo::input::BTN_DOWN;
  key(Action::Press, first);
  if (gap > 0) bobo::os::sleep_ms(static_cast<uint32_t>(gap));
  key(Action::Press, second);
  if (hold > 0) bobo::os::sleep_ms(static_cast<uint32_t>(hold));
  key(Action::Release, second);
  key(Action::Release, first);
  rt_kprintf("ARC_INJECT chord %s+%s gap %d hold %d, released at %lu ms\n", downFirst ? "down" : "up",
             downFirst ? "up" : "down", gap, hold, static_cast<unsigned long>(bobo::os::now_ms()));
}
MSH_CMD_EXPORT(bobo_chord, ARC-MENU test: Up+Down together [gap_ms hold_ms up|down]);

static void bobo_keyhold(int argc, char** argv) {
  if (argc < 3 || (strcmp(argv[1], "up") && strcmp(argv[1], "down"))) {
    rt_kprintf("usage: bobo_keyhold up|down <ms>\n");
    return;
  }
  const uint8_t code = !strcmp(argv[1], "up") ? bobo::input::BTN_UP : bobo::input::BTN_DOWN;
  key(bobo::input::Action::Press, code);
  bobo::os::sleep_ms(static_cast<uint32_t>(clampi(atoi(argv[2]), 1, 10000)));
  key(bobo::input::Action::Release, code);
  rt_kprintf("ARC_INJECT %s held %d ms\n", argv[1], atoi(argv[2]));
}
MSH_CMD_EXPORT(bobo_keyhold, ARC-MENU test: hold up|down for <ms>);

// bobo_arcset [page]: 设置 > 按键与手势 (the 快捷菜单 row) or the 快捷菜单 page itself, opened on the app loop
// (bobo_arc_poll_ui, called from bobo_app_sifli_poll_console like bobo_net ui).
#include <GfxRenderer.h>

#include <atomic>
#include <memory>

#include "MappedInputManager.h"
#include "activities/ActivityManager.h"
#include "activities/settings/ArcMenuSettingsActivity.h"
#include "activities/settings/FontDownloadActivity.h"
#include "activities/settings/SettingsActivity.h"
extern GfxRenderer renderer;  // app/bobo_app_sifli.cpp
extern MappedInputManager mappedInputManager;
extern ActivityManager activityManager;

namespace {
std::atomic<int> g_arcsetRequest{0};
}  // namespace

void bobo_arc_poll_ui() {
  const int r = g_arcsetRequest.exchange(0);
  if (r == 1) activityManager.goToSettings(static_cast<int>(SettingPage::Controls));
  if (r == 2) activityManager.pushActivity(std::make_unique<ArcMenuSettingsActivity>(renderer, mappedInputManager));
  if (r == 3) activityManager.pushActivity(std::make_unique<FontDownloadActivity>(renderer, mappedInputManager));
}

// bobo_fontlib: the cloud font library (FontDownloadActivity) over the current screen, as the reader's 字体 sheet
// opens it (2.5.5 font-list test, with bobo_tlsstall).
static void bobo_fontlib(int, char**) {
  g_arcsetRequest.store(3);
  rt_kprintf("ARC_INJECT fontlib requested\n");
}
MSH_CMD_EXPORT(bobo_fontlib, open the cloud font library page (font-list test));

// bobo_fontpark <family> | -u <family>: memory tests with another system font. Parks an installed family in
// /.fonts/_park_<family> (the registry skips '_' names; the boot clean-up keeps _park_), or puts it back. The UI cannot
// delete the system font (FontDetailActivity: no Delete for system families). Takes effect at the next boot.
#include <SdPaths.h>
#include <bobo/storage.h>
// bobo_fontpark -o <family>: live -> _old_<family>, i.e. a power loss inside the install swap (live retired, the
// staged copy not yet moved in); the boot clean-up must bring the family back.
static void bobo_fontpark(int argc, char** argv) {
  const bool undo = argc > 2 && !strcmp(argv[1], "-u");
  const bool retire = argc > 2 && !strcmp(argv[1], "-o");
  const char* family = argc > 1 ? argv[argc - 1] : nullptr;
  if (!family || (argc > 2 && !undo && !retire) || family[0] == '_' || family[0] == '.' || strchr(family, '/')) {
    rt_kprintf("usage: bobo_fontpark <family> | bobo_fontpark -u <family> | bobo_fontpark -o <family>\n");
    return;
  }
  char live[96], parked[96];
  snprintf(live, sizeof(live), "%s/%s", BOBO_SD_FONTS_HIDDEN, family);
  snprintf(parked, sizeof(parked), "%s/%s%s", BOBO_SD_FONTS_HIDDEN, retire ? "_old_" : "_park_", family);
  const char* from = undo ? parked : live;
  const char* to = undo ? live : parked;
  const bool ok = bobo::storage::exists(from) && !bobo::storage::exists(to) && bobo::storage::rename(from, to);
  rt_kprintf("BOBO_FONTS park: %s -> %s: %s (reboot to apply)\n", from, to, ok ? "ok" : "FAILED");
}
MSH_CMD_EXPORT(bobo_fontpark, test: park / restore an installed font family: bobo_fontpark [-u] <family>);

// bobo_comic bands <1|2|4>: the comic decoder's 8-bit work page (684 x 1216 = 831,744 B) taken in at least that many
// PSRAM row bands from the next comic opened (2.5.5 COMIC2: lib/Comic GrayPlane) - the banded path on a
// board whose PSRAM still has one block that size. 1 = normal (one block when there is one).
#include <ComicPageDecoder.h>
static void bobo_comic(int argc, char** argv) {
  if (argc > 2 && !strcmp(argv[1], "bands")) comic::GrayPlane::testMinParts = atoi(argv[2]) < 1 ? 1 : atoi(argv[2]);
  rt_kprintf("BOBO_COMIC bands>=%d (next comic opened)\n", comic::GrayPlane::testMinParts);
}
MSH_CMD_EXPORT(bobo_comic, test: comic work page in bands from the next open: bobo_comic bands <1|2|4>);

static void bobo_arcset(int argc, char** argv) {
  g_arcsetRequest.store(argc > 1 && !strcmp(argv[1], "page") ? 2 : 1);
  rt_kprintf("ARC_INJECT arcset %s requested\n", argc > 1 ? argv[1] : "settings");
}
MSH_CMD_EXPORT(bobo_arcset, ARC-MENU test: open 按键与手势 [page = the 快捷菜单 page]);