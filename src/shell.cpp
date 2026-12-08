// bobo-sifli M2 shell (SiFli-only glue): screen owner, light-app launcher,
// gesture -> light-app event mapping, display bench, TF test folder.
#include "shell.h"

#include <rtthread.h>
#ifdef BOBO_AB_LAYOUT
#include <board.h>  // hwp_mpi2: the slot alias tells which slot runs
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

#include "apps/lua/Gray4LuaCanvas.h"
#include "apps/lua/LuaHostSession.h"
#include "bobo/display.h"
#include "bobo/fs.h"
#include "bobo/input.h"
#include "bobo/log.h"
#include "bobo/mem.h"
#include "bobo/os.h"
#include "gray4_canvas.h"
#include "sifli_hal.h"
#include "test_pattern.h"
#include "ttf_text.h"
#include "ui/dirty.h"
#include "ui/fonts.h"
#include "shell_gesture.h"
#ifdef BOBO_AB_LAYOUT
#include "ui_spike.h"  // SF-M4: BoBo UI code on the panel (bobo-sifli/ui)
#include "bobo_app.h"  // SF-M6: BoBo's own activity framework / Home (bobo-sifli/app)
#endif

extern "C" {
extern const uint8_t bobo_font_ttf[];
extern const uint8_t bobo_ui_font_ttf[];
extern const uint8_t bobo_cjk_font_ttf[];
extern const uint8_t bobo_app_2048_main[], bobo_app_2048_main_end[];
extern const uint8_t bobo_app_2048_json[], bobo_app_2048_json_end[];
extern const uint8_t bobo_app_lights_main[], bobo_app_lights_main_end[];
extern const uint8_t bobo_app_lights_json[], bobo_app_lights_json_end[];
extern const uint8_t bobo_app_dice_main[], bobo_app_dice_main_end[];
extern const uint8_t bobo_app_dice_json[], bobo_app_dice_json_end[];
int bobo_tf_detect_level(void);
#ifdef BOBO_AB_LAYOUT
void bobo_ab_healthy(void);
int bobo_test_version(void);
#endif
}

namespace bobo::gfxspike {
void run(int steps);  // ui/gfx_screen.cpp (SF-M5)
}

namespace bobo::shell {
namespace {

using display::Waveform;
constexpr const char* kTag = "shell";
constexpr const char* kTestRoot = "/bobo-m2-test";

struct EmbeddedApp {
  const char* id;
  const uint8_t *main, *mainEnd, *json, *jsonEnd;
};
const EmbeddedApp kApps[] = {
    {"lua-2048", bobo_app_2048_main, bobo_app_2048_main_end, bobo_app_2048_json, bobo_app_2048_json_end},
    {"ink-lights", bobo_app_lights_main, bobo_app_lights_main_end, bobo_app_lights_json, bobo_app_lights_json_end},
    {"ink-dice", bobo_app_dice_main, bobo_app_dice_main_end, bobo_app_dice_json, bobo_app_dice_json_end},
};
constexpr int kAppCount = sizeof(kApps) / sizeof(kApps[0]);

struct Cmd {
  int op, a, b;
  char s[48];
};

// --- screen state (main thread, or the light-app task while an app runs) ---
Gray4Canvas* g_canvas = nullptr;
TtfText g_testFont;
ui::Fonts g_fonts;
ui::DirtyList g_dirty;
apps::lua::Gray4LuaCanvas* g_luaCanvas = nullptr;
apps::lua::LuaHostSession* g_session = nullptr;
os::QueueHandle g_cmds = nullptr;
int g_sel = 0;
bool g_panelFresh = true;  // nothing shown yet: the first refresh is a full one
std::string g_status;
uint32_t g_lastInputMs = 0;

// SF-M6: keys act on key-down unless the screen binds a long press (bobo::input KeyPolicy; the launcher opens
// an app with a long Up/Down press, the language page and BoBo's screens bind none).
void setLongPressKeys(bool upDownLong) {
  const input::KeyPolicy p{static_cast<uint16_t>(upDownLong ? 500 : 0), 0};
  input::setKeyPolicy(input::BTN_UP, p);
  input::setKeyPolicy(input::BTN_DOWN, p);
  input::setKeyPolicy(input::BTN_POWER, input::KeyPolicy{});
}

std::string jsonString(const std::string& json, const char* key) {
  const std::string k = std::string("\"") + key + "\"";
  size_t at = 0;
  while ((at = json.find(k, at)) != std::string::npos) {
    size_t p = at + k.size();
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n')) ++p;
    if (p < json.size() && json[p] == ':') {
      const size_t a = json.find('"', p + 1);
      const size_t b = a == std::string::npos ? a : json.find('"', a + 1);
      if (b != std::string::npos) return json.substr(a + 1, b - a - 1);
      return {};
    }
    at = p;
  }
  return {};
}

std::string appDir(const char* id) { return std::string(kTestRoot) + "/apps/" + id; }

bool installedOnTf(const char* id) {
  return fs::mounted(fs::Volume::Sd) && fs::exists(fs::Volume::Sd, (appDir(id) + "/main.lua").c_str());
}

bool testFolderPresent() { return fs::mounted(fs::Volume::Sd) && fs::isDirectory(fs::Volume::Sd, kTestRoot); }

const char* policyName() { return display::sifli::policyName(display::sifli::submitPolicy()); }

long ms(uint32_t t, uint32_t base) { return t ? static_cast<long>(t - base) : -1; }

// The driver's numbers (power on, scan, power off, frames) are final once the panel is idle again.
void logStats(const char* what, size_t rects) {
  const display::RefreshStats s = display::lastStats();
  const auto tl = display::sifli::lastTimeline();
  rt_kprintf(
      "BOBO_COMMIT what=%s policy=%s rects=%u boxes=%u px=%lu req=%s drv=%s frames=%u submit_ms=%lu visible_ms=%ld "
      "diff_us=%lu prep=%lu on=%lu scan=%lu frame_us=%lu off=%lu total=%lu completed=%lu errors=%lu\n",
      what, policyName(), static_cast<unsigned>(rects), static_cast<unsigned>(tl.boxes),
      static_cast<unsigned long>(tl.pixels), tl.drawMode, display::sifli::lastDriverMode(),
      static_cast<unsigned>(s.frames), static_cast<unsigned long>(tl.returned - tl.submitStart),
      ms(tl.visible, tl.submitStart), static_cast<unsigned long>(tl.diffUs), static_cast<unsigned long>(s.prepareMs),
      static_cast<unsigned long>(s.powerOnMs), static_cast<unsigned long>(s.scanMs),
      static_cast<unsigned long>(s.framePeriodUs), static_cast<unsigned long>(s.powerOffMs),
      static_cast<unsigned long>(s.totalMs), static_cast<unsigned long>(s.seq), static_cast<unsigned long>(s.errors));
}

// SF-M5: refresh statistics are printed from the loop once the panel has powered down, so the UI
// thread never waits for the power-down just to log.
char g_logWhat[32];
size_t g_logRects = 0;
bool g_logPending = false;

void flushLog(bool block) {
  if (!g_logPending) return;
  if (block) display::waitIdle();
  else if (!display::sifli::idle()) return;
  g_logPending = false;
  logStats(g_logWhat, g_logRects);
}

// dirty == nullptr: the backend diffs the frame against what it last submitted.
void show(Waveform mode, const char* what, bool backendDiff = false) {
  flushLog(true);
  if (g_panelFresh) mode = Waveform::Full;
  g_panelFresh = false;
  const size_t n = backendDiff ? 0 : g_dirty.size();
  // SF-M6: the Gray4 frame is in the panel's native orientation; the screens draw and collect dirty boxes in
  // portrait coordinates (Gray4Canvas).
  display::Rect rects[ui::DirtyList::kMax];
  for (size_t i = 0; i < n; ++i) rects[i] = g_canvas->toNative(g_dirty.data()[i]);
  display::submit(mode, backendDiff ? nullptr : rects, n, true);
  g_dirty.clear();
  snprintf(g_logWhat, sizeof(g_logWhat), "%s", what);
  g_logRects = n;
  g_logPending = true;
}

// The light-app session's display: the canvas's dirty rectangles.
class PanelSink final : public apps::lua::DisplaySink {
 public:
  void commit(bool half) override {
    char what[48];
    snprintf(what, sizeof(what), "%s%s", g_session ? g_session->id() : "app", half ? "/half" : "");
    show(half ? Waveform::Full : Waveform::Partial, what);
  }
};
PanelSink g_sink;

void onCallback(const apps::lua::CallbackTiming& t, void*) {
  rt_kprintf("BOBO_CB app=%s seq=%lu ev=%s total_ms=%lu lua_ms=%lu commit_ms=%lu commits=%lu instr=%lu\n",
             g_session ? g_session->id() : "?", static_cast<unsigned long>(t.seq), t.what,
             static_cast<unsigned long>(t.totalMs), static_cast<unsigned long>(t.totalMs - t.commitMs),
             static_cast<unsigned long>(t.commitMs), static_cast<unsigned long>(t.commits),
             static_cast<unsigned long>(t.instructions));
}

// --- launcher -----------------------------------------------------------------
constexpr int kRowTop = 230, kRowH = 132;

void text(int x, int y, const char* s, int px, uint8_t ink, bool bold = false) {
  const int w = g_fonts.draw(*g_canvas, x, y, s, px, ink, bold);
  g_dirty.add(x - 2, y, w + 4, g_fonts.lineHeight(px) + 2, g_canvas->width(), g_canvas->height());
}

void drawLauncher(Waveform mode) {
  Gray4Canvas& c = *g_canvas;
  const int W = c.width(), H = c.height();
  c.fill(Gray4Canvas::kWhite);
  g_dirty.add(0, 0, W, H, W, H);
  text(40, 56, "BoBo 轻应用 · 思澈 SF32LB57", 40, 0, true);
#ifdef BOBO_AB_LAYOUT
  {
    char sub[96];
    snprintf(sub, sizeof(sub), "bobo-sifli A/B 测试固件 v%d · 运行在 %c 区（不是正式系统）", bobo_test_version(),
             (hwp_mpi2->AAOAR ? 'B' : 'A'));
    text(40, 120, sub, 24, 5);
  }
#else
  text(40, 120, "bobo-sifli M2 测试固件（不是正式系统）", 24, 5);
#endif
  for (int i = 0; i < kAppCount; ++i) {
    const int y = kRowTop + i * kRowH;
    const std::string json(reinterpret_cast<const char*>(kApps[i].json), kApps[i].jsonEnd - kApps[i].json);
    std::string name = jsonString(json, "name");
    if (name.empty()) name = kApps[i].id;
    if (i == g_sel) c.fillRect(24, y, W - 48, kRowH - 20, 13);
    c.frameRect(24, y, W - 48, kRowH - 20, i == g_sel ? 4 : 2, 0);
    text(48, y + 14, name.c_str(), 36, 0, true);
    char sub[96];
    snprintf(sub, sizeof(sub), "%s  ·  %s", kApps[i].id, installedOnTf(kApps[i].id) ? "从 TF 卡加载" : "固件内置");
    text(48, y + 64, sub, 22, 5);
  }
  int y = H - 260;
  text(40, y, "点一下打开应用；侧键 ↑/↓ 选择，长按打开", 24, 3);
  text(40, y + 40, "应用里：从屏幕左边缘向右滑，或按电源键 = 返回", 24, 3);
  char line[128];
  snprintf(line, sizeof(line), "TF 卡：%s；测试目录 %s：%s", fs::mounted(fs::Volume::Sd) ? "已挂载" : "未挂载",
           kTestRoot, testFolderPresent() ? "存在（存档写在这里）" : "没有（存档只在内存里）");
  text(40, y + 80, line, 20, 6);
  if (!g_status.empty()) text(40, y + 116, g_status.c_str(), 22, 0, true);
  show(mode, "launcher");
}

// --- apps -----------------------------------------------------------------------
int findApp(const char* id) {
  for (int i = 0; i < kAppCount; ++i)
    if (!strcmp(kApps[i].id, id)) return i;
  return -1;
}

void launch(int index) {
  if (g_session || index < 0 || index >= kAppCount) return;
  const EmbeddedApp& e = kApps[index];
  apps::lua::AppSource src;
  src.id = e.id;
  char* tfSource = nullptr;
  if (installedOnTf(e.id)) {
    // The test copy on the TF card (bobo_install): read app.json and main.lua from it.
    const std::string dir = appDir(e.id);
    static char json[8192];
    size_t len = 0;
    if (fs::readAll(fs::Volume::Sd, (dir + "/app.json").c_str(), json, sizeof(json) - 1, len) ==
        fs::ReadResult::Ok) {
      json[len] = 0;
      src.appJson.assign(json, len);
    }
    tfSource = static_cast<char*>(mem::alloc(bobolua::kMaxSourceBytes, mem::Psram));
    if (tfSource && fs::readAll(fs::Volume::Sd, (dir + "/main.lua").c_str(), tfSource, bobolua::kMaxSourceBytes,
                                len) == fs::ReadResult::Ok) {
      src.source = tfSource;
      src.sourceLen = len;
    }
    BOBO_LOGI(kTag, "%s: loading from TF %s (%u B main.lua)", e.id, dir.c_str(), static_cast<unsigned>(src.sourceLen));
  } else {
    src.appJson.assign(reinterpret_cast<const char*>(e.json), e.jsonEnd - e.json);
    src.source = reinterpret_cast<const char*>(e.main);
    src.sourceLen = static_cast<size_t>(e.mainEnd - e.main);
    BOBO_LOGI(kTag, "%s: loading the firmware copy (%u B main.lua)", e.id, static_cast<unsigned>(src.sourceLen));
  }
  if (testFolderPresent()) src.dataDir = std::string(kTestRoot) + "/data/" + e.id;
  g_session = new apps::lua::LuaHostSession(*g_luaCanvas, g_sink);
  g_session->onCallback = onCallback;
  std::string error;
  if (!g_session->begin(src, "zh_CN", error)) {
    BOBO_LOGE(kTag, "%s: could not start: %s", e.id, error.c_str());
    g_status = std::string(e.id) + " 启动失败：" + error;
    delete g_session;
    g_session = nullptr;
    mem::free(tfSource);
    drawLauncher(Waveform::Partial);
    return;
  }
  mem::free(tfSource);  // begin() copied it
  g_status.clear();
}

void endSession() {
  const bool failed = g_session->result() == apps::lua::LuaHostSession::Result::Failed;
  if (failed) {
    g_status = std::string(g_session->id()) + " 出错：" + g_session->errorText();
    if (g_status.size() > 90) g_status.resize(90);
  }
  delete g_session;
  g_session = nullptr;
  drawLauncher(Waveform::Full);  // ghost-clearing pass back to the launcher
}

void postToApp(const bobolua::Event& e) {
  if (g_session && !g_session->done()) g_session->post(e);
}

#ifdef BOBO_AB_LAYOUT
// --- SF-M4: the BoBo UI spike screen ------------------------------------------------
bool g_spike = false;
bool g_boboApp = false;  // SF-M6: BoBo's activity loop owns the screen and input

// SF-M5: latency of one interaction, in rt_tick_get() ms. ev = the driver event (key: after the SDK
// button library's 20 ms debounce; touch: the FT5446 report), got = the shell dequeued it,
// gest = the gesture was recognized (key-down for immediate keys, finger-up for taps).
struct Latency {
  const char* src = "";
  uint32_t ev = 0, got = 0, gest = 0, prep = 0, renderDone = 0;
};
Latency g_lat;

// Selection/language changes on this page are UI interaction: DU on the changed boxes only (the
// backend diffs the frame), panel power-up started before rendering. The grey glyph edges DU
// quantizes come back with one GL16_FAST pass once the user pauses (display::sifli::settle()).
void spikeShow(Waveform mode, bool interactive = false) {
  if (interactive) {
    display::prepare(Waveform::Text);
    g_lat.prep = rt_tick_get();
  }
  const uint64_t t0 = os::now_us();
  uispike::render();
  const uint32_t renderMs = static_cast<uint32_t>((os::now_us() - t0) / 1000);
  g_lat.renderDone = rt_tick_get();
  show(interactive ? Waveform::Text : mode, "bobo-lang", /*backendDiff=*/true);
  rt_kprintf("BOBO_UI %s total_render_ms=%lu\n", uispike::lastReport(), static_cast<unsigned long>(renderMs));
  if (interactive && g_lat.ev) {
    const auto tl = display::sifli::lastTimeline();
    const uint32_t e = g_lat.ev;
    const uint32_t panelStart = tl.earlyPower ? tl.earlyPower : tl.powerOnStart >= e ? tl.powerOnStart : tl.scanStart;
    rt_kprintf(
        "BOBO_LAT src=%s ev->got=%ld ev->gesture=%ld ev->panel_start=%ld ev->render_done=%ld ev->submit=%ld "
        "ev->queued=%ld ev->drv_last_chunk=%ld ev->drv_copied=%ld ev->drv_prepared=%ld ev->power_on_done=%ld ev->scan_start=%ld ev->visible=%ld ev->returned=%ld render_ms=%lu "
        "diff_us=%lu boxes=%u px=%lu req=%s\n",
        g_lat.src, ms(g_lat.got, e), ms(g_lat.gest, e), ms(panelStart, e), ms(g_lat.renderDone, e),
        ms(tl.submitStart, e), ms(tl.queued, e), ms(tl.lastChunk, e), ms(tl.copied, e), ms(tl.prepared, e), ms(tl.powerOnDone, e), ms(tl.scanStart, e), ms(tl.visible, e),
        ms(tl.returned, e), static_cast<unsigned long>(renderMs), static_cast<unsigned long>(tl.diffUs),
        static_cast<unsigned>(tl.boxes), static_cast<unsigned long>(tl.pixels), tl.drawMode);
  }
  g_lat = Latency{};
}

void openSpike() {
  if (g_session) return;
  const uint64_t t0 = os::now_us();
  if (!uispike::begin(g_canvas, &g_dirty)) {
    BOBO_LOGE(kTag, "BoBo UI spike: init failed");
    return;
  }
  rt_kprintf("BOBO_UI init_ms=%lu\n", static_cast<unsigned long>((os::now_us() - t0) / 1000));
  g_spike = true;
  // Up/Down choose, power leaves; none of them has a long press here: act on key-down.
  setLongPressKeys(false);
  spikeShow(Waveform::Full);
}
#endif

void onGesture(const shell::Gesture& g) {
  using G = shell::Gesture::Type;
  static const char* const kNames[] = {"none", "tap", "long-tap", "swipe", "key", "key-long", "back"};
  BOBO_LOGI(kTag, "gesture %s at %d,%d d=%d,%d key=%s %lu ms", kNames[static_cast<int>(g.type)], g.x, g.y, g.dx,
            g.dy, shell::keyName(g.key), static_cast<unsigned long>(g.durationMs));
#ifdef BOBO_AB_LAYOUT
  if (g_spike) {
    const uispike::Result r = uispike::onGesture(g);
    if (r == uispike::Result::Redraw) {
      spikeShow(Waveform::Text, /*interactive=*/true);
    } else if (r == uispike::Result::Exit) {
      g_spike = false;
      setLongPressKeys(true);
      drawLauncher(Waveform::Full);
    }
    return;
  }
#endif
  if (g_session) {
    bobolua::Event e;
    switch (g.type) {
      case G::Tap:
      case G::LongTap:
        e.type = g.type == G::Tap ? bobolua::Event::Type::Tap : bobolua::Event::Type::LongTap;
        e.x = g.x;
        e.y = g.y;
        postToApp(e);
        break;
      case G::Swipe:
        e.type = bobolua::Event::Type::Swipe;
        e.x = g.x;
        e.y = g.y;
        e.dx = g.dx;
        e.dy = g.dy;
        postToApp(e);
        break;
      case G::Back:
        g_session->askExit();
        break;
      case G::KeyPress:
      case G::KeyLong:
        if (g.key == shell::Key::Power) {
          g_session->askExit();
        } else if (g.key == shell::Key::Up || g.key == shell::Key::Down) {
          e.type = bobolua::Event::Type::Key;
          e.key = g.key == shell::Key::Up ? bobolua::Key::Up : bobolua::Key::Down;
          e.longPress = g.type == G::KeyLong;
          postToApp(e);
        }
        break;
      default:
        break;
    }
    return;
  }
  // Launcher.
  if (g.type == G::Tap) {
    const int row = (g.y - kRowTop) / kRowH;
    if (g.y >= kRowTop && row < kAppCount && (g.y - kRowTop) % kRowH < kRowH - 20) {
      g_sel = row;
      launch(row);
    }
  } else if (g.type == G::KeyPress && (g.key == shell::Key::Up || g.key == shell::Key::Down)) {
    g_sel = (g_sel + (g.key == shell::Key::Up ? kAppCount - 1 : 1)) % kAppCount;
    drawLauncher(Waveform::Partial);
  } else if (g.type == G::KeyLong && (g.key == shell::Key::Up || g.key == shell::Key::Down)) {
    launch(g_sel);
  }
}

// --- display bench (M2 before/after numbers; SF-M5: per waveform, visible vs total) ---------
// wave 0: the M2 counter box, Waveform::Partial (GL16_FAST); 1: same box, Waveform::Text (DU);
// 2: a box of the same size in the 1-bit frame (landscape), Waveform::Fast (-> DU on Mono1).
void bench(int count, int policyAndWave) {
  using display::sifli::SubmitPolicy;
  const int policy = policyAndWave & 15, wave = policyAndWave >> 4;
  const SubmitPolicy p = policy == 2   ? SubmitPolicy::FullFrameLegacy
                         : policy == 1 ? SubmitPolicy::FullFrame
                                       : SubmitPolicy::DirtyRects;
  const SubmitPolicy saved = display::sifli::submitPolicy();
  display::sifli::setSubmitPolicy(p);
  const char* wname = wave == 1 ? "text" : wave == 2 ? "mono" : "partial";
  Gray4Canvas& c = *g_canvas;
  flushLog(true);
  display::frame(display::Format::Gray4);
  uint64_t t0 = os::now_us();
  drawTestPattern(c, g_testFont, 1);
  uint32_t render = static_cast<uint32_t>((os::now_us() - t0) / 1000u);
  display::submit(Waveform::Full, nullptr, 0, true);
  display::waitIdle();
  g_panelFresh = false;
  rt_kprintf("BOBO_BENCH policy=%s wave=%s i=0 what=pattern render_ms=%lu\n", policyName(), wname,
             static_cast<unsigned long>(render));
  logStats("bench-pattern", 0);
  const CounterBox b = updateCounterBox(c);
  display::FrameInfo mono{};
  if (wave == 2) {
    // The same screen in the 1-bit frame (white), shown once, then the counter box toggles there.
    mono = display::frame(display::Format::Mono1);
    memset(mono.pixels, 0xff, mono.stride * mono.height);
    display::submit(Waveform::Full, nullptr, 0, true);
    display::waitIdle();
  }
  uint32_t submits[64], visibles[64], totals[64];
  const int n = std::min(count, 64);
  for (int i = 1; i <= n; ++i) {
    os::sleep_ms(1000);
    t0 = os::now_us();
    display::Rect r{static_cast<int16_t>(b.x), static_cast<int16_t>(b.y), static_cast<int16_t>(b.w),
                    static_cast<int16_t>(b.h)};
    if (wave == 2) {
      // Portrait box (x, y, w, h) -> landscape rows 683-x.., columns y..; alternate black / white stripes.
      const int r0 = mono.height - (b.x + b.w), r1 = mono.height - 1 - b.x;
      const int c0 = b.y & ~7, c1 = (b.y + b.h - 1) | 7;
      for (int row = r0; row <= r1; ++row)
        for (int col = c0 / 8; col <= c1 / 8; ++col)
          mono.pixels[row * mono.stride + col] = ((row / 8 + i) & 1) ? 0x00 : 0xff;
      r = display::Rect{static_cast<int16_t>(c0), static_cast<int16_t>(r0), static_cast<int16_t>(c1 - c0 + 1),
                        static_cast<int16_t>(r1 - r0 + 1)};
    } else {
      drawUpdateCounter(c, g_testFont, static_cast<unsigned>(i + 1));
    }
    render = static_cast<uint32_t>((os::now_us() - t0) / 1000u);
    if (wave != 2) r = c.toNative(r);  // the counter box is drawn in portrait coordinates (Gray4Canvas)
    display::submit(wave == 0 ? Waveform::Partial : wave == 1 ? Waveform::Text : Waveform::Fast, &r, 1, true);
    const auto tl = display::sifli::lastTimeline();
    display::waitIdle();
    const display::RefreshStats s = display::lastStats();
    submits[i - 1] = tl.returned - tl.submitStart;
    visibles[i - 1] = tl.visible ? tl.visible - tl.submitStart : 0;
    totals[i - 1] = s.totalMs;
    rt_kprintf("BOBO_BENCH policy=%s wave=%s i=%d render_ms=%lu submit_ms=%lu visible_ms=%lu req=%s drv=%s frames=%u "
               "total=%lu on=%lu scan=%lu off=%lu px=%lu\n",
               policyName(), wname, i, static_cast<unsigned long>(render), static_cast<unsigned long>(submits[i - 1]),
               static_cast<unsigned long>(visibles[i - 1]), tl.drawMode, display::sifli::lastDriverMode(),
               static_cast<unsigned>(s.frames), static_cast<unsigned long>(s.totalMs),
               static_cast<unsigned long>(s.powerOnMs), static_cast<unsigned long>(s.scanMs),
               static_cast<unsigned long>(s.powerOffMs), static_cast<unsigned long>(tl.pixels));
  }
  std::sort(submits, submits + n);
  std::sort(visibles, visibles + n);
  std::sort(totals, totals + n);
  if (n > 0)
    rt_kprintf("BOBO_BENCH_SUMMARY policy=%s wave=%s n=%d submit_ms min=%lu median=%lu max=%lu | visible_ms min=%lu "
               "median=%lu max=%lu | driver total (incl. power-off) min=%lu median=%lu max=%lu\n",
               policyName(), wname, n, static_cast<unsigned long>(submits[0]),
               static_cast<unsigned long>(submits[n / 2]), static_cast<unsigned long>(submits[n - 1]),
               static_cast<unsigned long>(visibles[0]), static_cast<unsigned long>(visibles[n / 2]),
               static_cast<unsigned long>(visibles[n - 1]), static_cast<unsigned long>(totals[0]),
               static_cast<unsigned long>(totals[n / 2]), static_cast<unsigned long>(totals[n - 1]));
  if (wave == 2) display::frame(display::Format::Gray4);  // back to the Gray4 screens
  display::sifli::setSubmitPolicy(saved);
}

// --- TF card test folder ------------------------------------------------------
void listOne(const fs::DirEntry& e, void*) {
  rt_kprintf("  %s%s  %lu\n", e.name, e.directory ? "/" : "", static_cast<unsigned long>(e.size));
}

void ls(const char* path) {
  rt_kprintf("ls %s:\n", path);
  const int n = fs::list(fs::Volume::Sd, path, listOne, nullptr);
  rt_kprintf("ls %s: %d entries\n", path, n);
}

bool install() {
  if (!fs::mounted(fs::Volume::Sd)) {
    g_status = "没有 TF 卡，无法安装测试目录";
    return false;
  }
  bool ok = fs::makeDirs(fs::Volume::Sd, (std::string(kTestRoot) + "/data").c_str());
  static const char kReadme[] =
      "bobo-sifli M2 test folder: BoBo light apps (Lua) and their saves, written by the bobo-sifli test firmware.\r\n"
      "Safe to delete. The test firmware removes it with the console command bobo_cleanup.\r\n";
  ok = ok && fs::writeAll(fs::Volume::Sd, (std::string(kTestRoot) + "/README.txt").c_str(), kReadme,
                          sizeof(kReadme) - 1);
  for (const auto& a : kApps) {
    const std::string dir = appDir(a.id);
    ok = ok && fs::makeDirs(fs::Volume::Sd, dir.c_str());
    ok = ok && fs::writeAll(fs::Volume::Sd, (dir + "/app.json").c_str(), a.json, a.jsonEnd - a.json);
    ok = ok && fs::writeAll(fs::Volume::Sd, (dir + "/main.lua").c_str(), a.main, a.mainEnd - a.main);
  }
  BOBO_LOGI(kTag, "install into %s: %s", kTestRoot, ok ? "ok" : "FAILED");
  ls(kTestRoot);
  return ok;
}

bool cleanup() {
  if (!fs::mounted(fs::Volume::Sd)) return false;
  const bool ok = !fs::exists(fs::Volume::Sd, kTestRoot) || fs::removeTree(fs::Volume::Sd, kTestRoot);
  BOBO_LOGI(kTag, "cleanup %s: %s, still there: %s", kTestRoot, ok ? "ok" : "FAILED",
            fs::exists(fs::Volume::Sd, kTestRoot) ? "yes" : "no");
  ls("/");
  return ok;
}

void stat() {
  flushLog(true);
  logStats("last", 0);
  const auto sram = mem::stats(mem::Internal), ps = mem::stats(mem::Psram);
  const auto fc = g_fonts.cacheStats();
  rt_kprintf("BOBO_MEM sram total=%u free=%u min_free=%u | psram total=%u free=%u min_free=%u | glyph cache hits=%lu "
             "misses=%lu bytes=%lu | policy=%s | tf=%s detect=%d\n",
             static_cast<unsigned>(sram.total), static_cast<unsigned>(sram.free), static_cast<unsigned>(sram.minFree),
             static_cast<unsigned>(ps.total), static_cast<unsigned>(ps.free), static_cast<unsigned>(ps.minFree),
             static_cast<unsigned long>(fc.hits), static_cast<unsigned long>(fc.misses),
             static_cast<unsigned long>(fc.bytes), policyName(), fs::mounted(fs::Volume::Sd) ? "mounted" : "none",
             bobo_tf_detect_level());
}

#ifdef BOBO_AB_LAYOUT
// The dev screens (language page, launcher, GfxRenderer page) take the panel and input from BoBo's loop.
void leaveApp() {
  if (!g_boboApp) return;
  bobo_app_suspend();
  g_boboApp = false;
  display::frame(display::Format::Gray4);
}
#else
void leaveApp() {}
#endif

void handle(const Cmd& c) {
  switch (c.op) {
    case BOBO_CMD_RUN: {
      const int i = findApp(c.s);
      if (i < 0)
        BOBO_LOGW(kTag, "no app %s", c.s);
      else if (g_session)
        BOBO_LOGW(kTag, "%s is running", g_session->id());
      else
        launch(i);
      break;
    }
    case BOBO_CMD_EXIT:
      if (g_session) g_session->askExit();
      break;
    case BOBO_CMD_BENCH:
      if (g_session) {
        BOBO_LOGW(kTag, "bench: exit the app first");
        break;
      }
      bench(c.a, c.b);
      break;
    case BOBO_CMD_INSTALL:
      if (!g_session) {
        install();
        drawLauncher(Waveform::Partial);
      }
      break;
    case BOBO_CMD_CLEANUP:
      if (!g_session) {
        cleanup();
        drawLauncher(Waveform::Partial);
      }
      break;
    case BOBO_CMD_LAUNCHER:
      if (!g_session) {
        leaveApp();
        drawLauncher(Waveform::Full);
      }
      break;
    case BOBO_CMD_STAT:
      stat();
      break;
#ifdef BOBO_AB_LAYOUT
    case BOBO_CMD_UI:
      if (!g_session) {
        leaveApp();
        openSpike();
      }
      break;
    case BOBO_CMD_APP:  // SF-M6: back to BoBo's own screens (Home stack as it was)
      if (!g_session && !g_boboApp) {
        flushLog(true);
        g_spike = false;
        setLongPressKeys(false);
        g_boboApp = bobo_app_resume();
      }
      break;
    case BOBO_CMD_GFX:  // SF-M5: BoBo's GfxRenderer page; bobo_ui goes back to the language page
      if (!g_session) {
        leaveApp();
        flushLog(true);
        g_spike = false;
        setLongPressKeys(false);
        gfxspike::run(c.a);
      }
      break;
#endif
    case BOBO_CMD_LS:
      ls(c.s[0] ? c.s : "/");
      break;
    case BOBO_CMD_POLICY:
      display::sifli::setSubmitPolicy(c.a == 2   ? display::sifli::SubmitPolicy::FullFrameLegacy
                                      : c.a == 1 ? display::sifli::SubmitPolicy::FullFrame
                                                 : display::sifli::SubmitPolicy::DirtyRects);
      BOBO_LOGI(kTag, "submit policy %s", policyName());
      break;
    default:
      break;
  }
}

}  // namespace

void run() {
  if (!display::begin(false)) {
    BOBO_LOGE(kTag, "panel failed; halting");
    for (;;) os::sleep_ms(1000);
  }
  const auto caps = display::caps();
  const display::FrameInfo g4 = display::frame(display::Format::Gray4);  // native 1216 x 684 (SF-M6)
  g_canvas = new Gray4Canvas(g4.pixels, g4.height, g4.width);         // drawn in portrait 684 x 1216
  g_cmds = os::queue_create(4, sizeof(Cmd));
  if (!g_testFont.init(bobo_font_ttf) || !g_fonts.init(bobo_ui_font_ttf, bobo_cjk_font_ttf))
    BOBO_LOGE(kTag, "font init failed");
  apps::lua::Gray4LuaCanvas::Config cfg;
  cfg.statusBarHeight = 0;
  cfg.touch = true;
  cfg.keyMask = (1u << static_cast<int>(bobolua::Key::Up)) | (1u << static_cast<int>(bobolua::Key::Down));
  cfg.scalePercent = 142;  // 684 / 480 against the 480x800 reference
  const int px[5] = {22, 26, 32, 40, 56};
  memcpy(cfg.fontPx, px, sizeof(px));
  g_luaCanvas = new apps::lua::Gray4LuaCanvas(*g_canvas, g_fonts, g_dirty, cfg);
  input::begin();
  setLongPressKeys(true);
  BOBO_LOGI(kTag, "ready: %dx%d Gray4 (native %ux%u), fonts %s, TF %s", g_canvas->width(), g_canvas->height(),
            caps.width, caps.height,
            g_fonts.hasFallback() ? "BoBoSerifSC-Base" : "?",
            fs::mounted(fs::Volume::Sd) ? "mounted" : "not mounted");
#ifdef BOBO_AB_LAYOUT
  // SF-M6: boot into BoBo itself - the activity framework and Home from feature/port (bobo-sifli/app). The
  // language page / light-app launcher stay reachable from the console (bobo_ui / bobo_home launcher).
  if (bobo_app_begin()) {
    g_boboApp = true;
  } else {
    openSpike();
    if (!g_spike) drawLauncher(Waveform::Full);  // BoBo UI failed to start: the launcher still works
  }
  bobo_ab_healthy();  // the first screen is on the panel: confirm this image (bobo::ota::markValid)
#else
  drawLauncher(Waveform::Full);
#endif
  for (;;) {
    Cmd cmd;
    while (os::queue_recv(g_cmds, &cmd, os::kNoWait)) handle(cmd);
#ifdef BOBO_AB_LAYOUT
    if (g_boboApp) {
      bobo_app_tick();  // one BoBo loop pass; waits for input up to its next deadline (<= 50 ms)
      continue;
    }
#endif
    input::Event e;
    if (input::poll(e, 20)) {
      const uint32_t got = rt_tick_get();
      g_lastInputMs = got;
#ifdef BOBO_AB_LAYOUT
      // A finger on the BoBo screen: start the panel supply now; the tap is recognized at finger-up
      // and its refresh then finds the panel powered (SF-M5).
      if (g_spike && e.kind == input::Kind::Touch && e.action == input::Action::Down)
        display::prepare(Waveform::Ui);
#endif
      shell::Gesture g;
      if (shell::toGesture(e, g)) {
        const bool injected = (e.flags & input::kInjected) != 0;
        g_lat.src = e.kind == input::Kind::Key ? (injected ? "key(injected)" : "key") : (injected ? "tap(injected)" : "tap");
        g_lat.ev = e.tMs;
        g_lat.got = got;
        g_lat.gest = rt_tick_get();
        onGesture(g);
      }
    }
    if (g_session && g_session->done()) endSession();
    const uint32_t now = rt_tick_get();
    display::sifli::tick(now);
    flushLog(false);
    // Grey edges after DU interaction updates: one GL16_FAST pass once the user pauses.
    if (display::sifli::settlePending() && now - g_lastInputMs > 1500u && display::sifli::idle()) {
      display::sifli::settle();
      snprintf(g_logWhat, sizeof(g_logWhat), "settle");
      g_logRects = 1;
      g_logPending = true;
    }
  }
}
}  // namespace bobo::shell

extern "C" int bobo_shell_post(int op, int a, int b, const char* s) {
  if (!bobo::shell::g_cmds) return -1;
  bobo::shell::Cmd c{op, a, b, {}};
  if (s) snprintf(c.s, sizeof(c.s), "%s", s);
  return bobo::os::queue_send(bobo::shell::g_cmds, &c, bobo::os::ms(100)) ? 0 : -1;
}

// Debug input (console): synthetic raw events through bobo::input::post(), the same queue the drivers fill;
// the event layer classifies them like real ones. Coordinates are portrait screen points (684 x 1216), sent
// in the panel-native frame the touch driver reports in.
namespace {
void postTouch(bobo::input::Action a, int px, int py) {
  bobo::input::Event e;
  e.kind = bobo::input::Kind::Touch;
  e.action = a;
  e.x = static_cast<int16_t>(py);
  e.y = static_cast<int16_t>(bobo::shell::kPortraitW - 1 - px);
  bobo::input::post(e);
}
}  // namespace

extern "C" int bobo_shell_inject_key(const char* name, int longPress) {
  using namespace bobo::input;
  const uint8_t k = !strcmp(name, "up") ? BTN_UP : !strcmp(name, "down") ? BTN_DOWN : !strcmp(name, "power") ? BTN_POWER : 0xff;
  if (k == 0xff) return -1;
  Event e;
  e.kind = Kind::Key;
  e.code = k;
  e.action = Action::Press;
  post(e);
  bobo::os::sleep_ms(longPress ? 700 : 80);
  e.action = Action::Release;
  e.tMs = 0;
  return post(e) ? 0 : -1;
}

extern "C" int bobo_shell_inject_swipe(const char* dir, int x, int y) {
  using namespace bobo::input;
  int dx = 0, dy = 0;
  if (!strcmp(dir, "left")) dx = -1;
  else if (!strcmp(dir, "right")) dx = 1;
  else if (!strcmp(dir, "up")) dy = -1;
  else if (!strcmp(dir, "down")) dy = 1;
  else return -1;
  postTouch(Action::Down, x, y);
  bobo::os::sleep_ms(60);
  postTouch(Action::Move, x + dx * 120, y + dy * 120);
  bobo::os::sleep_ms(60);
  postTouch(Action::Up, x + dx * 240, y + dy * 240);
  return 0;
}

extern "C" int bobo_shell_inject_tap(int x, int y) {
  using namespace bobo::input;
  postTouch(Action::Down, x, y);
  bobo::os::sleep_ms(80);
  postTouch(Action::Up, x, y);
  return 0;
}