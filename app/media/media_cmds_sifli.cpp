// bobo-sifli SF-MEDIA: console for the media fixes U6 / U8 / U10.
// Every action that touches BoBo's objects runs on the UI loop (bobo_media_poll_ui, from bobo_app_sifli.cpp).
//   bobo_media posters               the 画报 library on the card: every /.bobo/poster/<id>/*.bmp and the 我的图片
//                                    BMPs (/sleep.bmp, /sleep, /.sleep) with width x height x bpp and bytes (read-only)
//   bobo_media huabao                open 画报 (HuabaoActivity) as the 应用 grid does
//   bobo_media huabao tab <0|1|2>    as a tap on 当前 / 画报库 / 设置
//   bobo_media huabao filter <0..3>  as a tap on 推送 / 收藏 / 最近 / 我的图片
//   bobo_media huabao item <i>       as a tap on library cell i (opens the full-screen preview); the command is
//                                    the input edge of the next refresh, so BOBO_LAT ev->visible = command -> visible
//   bobo_media huabao info | close | state
//   bobo_media hist [x y w h]        grey-level histogram of what the glass shows (portrait rectangle; default: all)
//   bobo_media picker                open the system music picker (the official music app's 系统播放 page)
//   bobo_media pickertap <row>       tap row <row> of the picker (its own geometry: top() + rowH() * row)
//   bobo_media np | npstop           the playback service's session (phase, route, position, title) / stop it
//   bobo_media font                  the reader's TTF face: family, size, 4 bpp (16 levels) or 2 bpp, its ink style
//   bobo_media ink <dark> <gamma%> [lo%] [hi%]   try another coverage -> ink ramp for the 16-level faces (RAM only)
//   bobo_media pickerfind <name> | choosertap <row>   the picker row of a /Music entry; a tap on the music app's chooser
//   bobo_media vol [n|restore]       SETTINGS.speakerVolume in RAM only (never saved here); restore = the value
//                                    before the first change
// Test hooks only: the 画报 commands act on HuabaoActivity's own targets (act(), the code a tap runs), reached
// through an access override of its private members in this file only (same class layout).
#include <finsh.h>
#include <rtthread.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Test-only access to the screens' private state (see the header comment): every BoBo header below.
#define private public
#define protected public
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <Logging.h>
#include <Memory.h>
#include <SdPaths.h>
#include <bobo/input.h>
#include <bobo/storage.h>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "activities/Activity.h"
#include "activities/RenderLock.h"
#include "apps/OfficialMusic.h"
#include "audio/LocalPlayback.h"
#include "bobo_app_sifli.h"
#include "components/UITheme.h"
#include "poster/PosterImage.h"
#include "poster/PosterStore.h"
#include "sifli_hal.h"
#include "util/PsramString.h"
#include "activities/ActivityManager.h"
#include "activities/apps/HuabaoActivity.h"
#undef protected
#undef private

#include "audio/LocalDecoder.h"
#include "services/PlaybackService.h"
#include "SdCardFontSystem.h"

extern MappedInputManager mappedInputManager;
extern GfxRenderer renderer;
extern "C" int bobo_shell_inject_tap(int x, int y);
namespace media::podcast {
bool openBrowser(GfxRenderer&, MappedInputManager&) __attribute__((weak));  // as OfficialMusicPicker.cpp
}

namespace {
enum : int { kNone = 0, kHuabao, kHTab, kHFilter, kHItem, kHInfo, kHClose, kHState, kPicker, kPickerTap, kInk, kPosters };
std::atomic<int> g_req{kNone};
int g_arg = 0;  // kInk: stem_darkening | gamma% << 1 | lo% << 10 | hi% << 17 (no static InkStyle: SRAM)

// SdCardFontSystem.h comes in before the access override above (force-included prelude): its private reader face
// is read through an explicit instantiation (which skips access checks) - test console only.
template <typename Tag, typename Tag::type M>
struct MediaRob {
  friend typename Tag::type mediaGet(Tag) { return M; }
};
struct TtfTag {
  using type = std::unique_ptr<TtfEpdFont> SdCardFontSystem::*;
  friend type mediaGet(TtfTag);
};
struct FamTag {
  using type = std::string SdCardFontSystem::*;
  friend type mediaGet(FamTag);
};
template struct MediaRob<TtfTag, &SdCardFontSystem::ttf_>;
template struct MediaRob<FamTag, &SdCardFontSystem::ttfFamily_>;

// The reader's TTF face (SdCardFontSystem): family, size, 4 bpp (16 levels) or 2 bpp, its ink style.
void fontLine() {
  const auto& s = sdFontSystem.readerInkStyle();
  const auto& ttf = sdFontSystem.*mediaGet(TtfTag{});
  int bits = 0;
  if (ttf) {
    const EpdFontFamily fam = ttf->family();
    const EpdFontData* d = fam.getData(EpdFontFamily::REGULAR);
    bits = !d ? 0 : d->is4Bit ? 4 : d->is2Bit ? 2 : 1;
  }
  rt_kprintf("BOBO_MEDIA font family=%s size=%u bits=%d ink4_pages=%d | ink style: stem_darkening=%d gamma=%d%% lo=%d%% hi=%d%%\n",
             (sdFontSystem.*mediaGet(FamTag{})).c_str(), unsigned(sdFontSystem.readerPointSize()), bits,
             display.supportsInk4() ? 1 : 0, s.stemDarkening ? 1 : 0, int(s.gamma * 100 + 0.5f), int(s.lo * 100 + 0.5f),
             int(s.hi * 100 + 0.5f));
}
int g_volBefore1 = 0;  // SETTINGS.speakerVolume before the first change + 1 (0: unchanged; .bss)

void inputEdge() {
  bobo::input::Event e;
  e.tMs = rt_tick_get();
  e.kind = bobo::input::Kind::Key;
  e.action = bobo::input::Action::Press;
  e.flags = bobo::input::kInjected;
  bobo::app_sifli::noteInputEdge(e);
}

HuabaoActivity* huabao() {
  Activity* a = activityManager.currentActivity.get();
  return a && a->name == "Huabao" ? static_cast<HuabaoActivity*>(a) : nullptr;
}

// What a tap on the target with this action (and index, -1 = any) runs; false when the screen has none.
bool tapTarget(HuabaoActivity* h, HuabaoActivity::Action action, int index) {
  RenderLock lock;
  for (const auto& t : h->targets_) {
    if (t.action != action || (index >= 0 && t.index != index)) continue;
    const HuabaoActivity::Target copy = t;
    inputEdge();
    h->act(copy);
    return true;
  }
  return false;
}

void huabaoState(HuabaoActivity* h) {
  rt_kprintf("BOBO_MEDIA huabao tab=%d filter=%d items=%u cells=%u page=%d/%d previewing=%d targets=%u", int(h->tab_),
             int(h->filter_), unsigned(h->items_.size()), unsigned(h->cells_.size()), h->page_, h->pages_,
             h->previewing_ ? 1 : 0, unsigned(h->targets_.size()));
  if (h->previewing_) rt_kprintf(" preview=%s landscape=%d", h->preview_.path, h->preview_.landscape ? 1 : 0);
  rt_kprintf("\n");
  int n = 0;
  for (const auto& c : h->cells_) {
    if (n >= 16) break;
    const auto& it = h->items_[c.item];
    rt_kprintf("BOBO_MEDIA cell %d page=%d kind=%d landscape=%d new=%d path=%s\n", n++, c.page, int(it.ref.kind),
               it.landscape ? 1 : 0, it.isNew ? 1 : 0, it.path);
  }
}

bool bmpInfo(const char* path, int& w, int& h, int& bpp, size_t& bytes) {
  bobo::storage::File f;
  if (!bobo::storage::openFileForRead("MEDIA", path, f)) return false;
  uint8_t hdr[30];
  bytes = f.fileSize();
  if (f.read(hdr, sizeof(hdr)) != static_cast<int>(sizeof(hdr)) || hdr[0] != 'B' || hdr[1] != 'M') return false;
  w = static_cast<int32_t>(hdr[18] | (hdr[19] << 8) | (hdr[20] << 16) | (static_cast<uint32_t>(hdr[21]) << 24));
  h = static_cast<int32_t>(hdr[22] | (hdr[23] << 8) | (hdr[24] << 16) | (static_cast<uint32_t>(hdr[25]) << 24));
  bpp = hdr[28] | (hdr[29] << 8);
  return true;
}

bool endsBmp(const char* n) {
  const size_t l = strlen(n);
  return l > 4 && (!strcmp(n + l - 4, ".bmp") || !strcmp(n + l - 4, ".BMP"));
}

void listBmps(const char* dirPath, int depth, int& count) {
  bobo::storage::File dir = bobo::storage::open(dirPath);
  if (!dir || !dir.isDirectory()) return;
  std::vector<std::string> subdirs;
  for (bobo::storage::File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    char name[96];
    if (!f.getName(name, sizeof(name))) continue;
    const std::string path = std::string(dirPath) + "/" + name;
    if (f.isDirectory()) {
      if (depth > 0) subdirs.push_back(path);
      continue;
    }
    if (!endsBmp(name)) continue;
    f.close();
    int w = 0, h = 0, bpp = 0;
    size_t bytes = 0;
    const bool ok = bmpInfo(path.c_str(), w, h, bpp, bytes);
    rt_kprintf("BOBO_MEDIA bmp %s %dx%d %dbpp %u B%s\n", path.c_str(), w, h, bpp, unsigned(bytes), ok ? "" : " (no BMP header)");
    ++count;
  }
  dir.close();
  for (const auto& s : subdirs) listBmps(s.c_str(), depth - 1, count);
}

void posters() {
  int count = 0;
  listBmps(sdpaths::kPosterDir, 1, count);
  int w = 0, h = 0, bpp = 0;
  size_t bytes = 0;
  if (bmpInfo("/sleep.bmp", w, h, bpp, bytes)) {
    rt_kprintf("BOBO_MEDIA bmp /sleep.bmp %dx%d %dbpp %u B\n", w, h, bpp, unsigned(bytes));
    ++count;
  }
  listBmps("/sleep", 0, count);
  listBmps("/.sleep", 0, count);
  rt_kprintf("BOBO_MEDIA posters done: %d BMP, screen %dx%d (portrait)\n", count, renderer.getScreenWidth(),
             renderer.getScreenHeight());
}

void hist(int x0, int y0, int w, int h) {
  namespace d = bobo::display;
  const d::FrameInfo g4 = d::sifli::peek(d::Format::Gray4);
  const d::FrameInfo m1 = d::sifli::peek(d::Format::Mono1);
  const bool mono = d::sifli::shownFormat() == d::Format::Mono1;
  const int width = g4.height, height = g4.width;  // portrait; (x, y) = native row width-1-x, column y
  x0 = std::clamp(x0, 0, width);
  y0 = std::clamp(y0, 0, height);
  w = std::clamp(w, 0, width - x0);
  h = std::clamp(h, 0, height - y0);
  uint32_t count[16] = {};
  for (int y = y0; y < y0 + h; ++y) {
    for (int x = x0; x < x0 + w; ++x) {
      const int r = width - 1 - x;
      uint8_t level;
      if (mono) {
        level = ((m1.pixels[r * m1.stride + y / 8] >> (7 - (y & 7))) & 1) ? 15 : 0;
      } else {
        const uint8_t b = g4.pixels[r * g4.stride + y / 2];
        level = (y & 1) ? static_cast<uint8_t>(b >> 4) : static_cast<uint8_t>(b & 15u);
      }
      ++count[level];
    }
  }
  int levels = 0;
  rt_kprintf("BOBO_MEDIA hist %s rect=%d,%d,%dx%d:", mono ? "mono1" : "gray4", x0, y0, w, h);
  for (int i = 0; i < 16; ++i) {
    if (count[i]) ++levels;
    rt_kprintf(" %d:%lu", i, static_cast<unsigned long>(count[i]));
  }
  rt_kprintf(" | levels=%d\n", levels);
}

// The picker's own geometry (OfficialMusicPicker.cpp rowH()/top()).
void pickerTap(int row) {
  const auto& m = UITheme::getInstance().getMetrics();
  const int rowH = (renderer.getScreenHeight() - m.topPadding - m.headerHeight) / 11;
  const int top = m.topPadding + m.headerHeight + rowH;
  const int x = renderer.getScreenWidth() / 2, y = top + rowH * row + rowH / 2;
  rt_kprintf("BOBO_MEDIA pickertap row=%d -> tap %d,%d (rowH=%d top=%d)\n", row, x, y, rowH, top);
  bobo_shell_inject_tap(x, y);
}

// The row of `name` on the picker's first /Music page, found the way its scanStep() lists (same iteration order,
// same filters, 5 per page, the 播客目录 row first when that browser is linked).
void pickerFind(const char* name) {
  const bool podcast = ::media::podcast::openBrowser != nullptr;
  bobo::storage::File dir = bobo::storage::open("/Music");
  if (!dir || !dir.isDirectory()) {
    rt_kprintf("BOBO_MEDIA pickerfind: no /Music\n");
    return;
  }
  int row = podcast ? 1 : 0, shown = 0, found = -1;
  for (bobo::storage::File f = dir.openNextFile(); f && shown < 5; f = dir.openNextFile()) {
    char n[256]{};
    const auto len = f.getName(n, sizeof(n));
    if (!len || len >= sizeof(n) - 1) continue;
    const std::string path = std::string("/Music/") + n;
    if (bobo::svc::validatePlaybackMedia({bobo::svc::MediaKind::Sd, path, {}}) != bobo::svc::Result::Ok) continue;
    const bool folder = f.isDirectory();
    if (!folder && bobo::audio::playback::formatOf(n) == bobo::audio::playback::Format::Unsupported) continue;
    rt_kprintf("BOBO_MEDIA pickerfind row %d: %s%s\n", row, n, folder ? "/" : "");
    if (!strcmp(n, name)) found = row;
    ++row;
    ++shown;
  }
  dir.close();
  rt_kprintf("BOBO_MEDIA pickerfind %s -> row %d (podcast row %d)\n", name, found, podcast ? 1 : 0);
}

const char* phaseName(bobo::svc::PlaybackPhase p) {
  switch (p) {
    case bobo::svc::PlaybackPhase::Playing:
      return "playing";
    case bobo::svc::PlaybackPhase::Paused:
      return "paused";
    case bobo::svc::PlaybackPhase::Interrupted:
      return "interrupted";
    default:
      return "idle";
  }
}

void np() {
  const auto s = bobo::audio::playback::snapshot();
  rt_kprintf("BOBO_MEDIA np session=%lu phase=%s route=%s index=%u/%u pos=%lu ms dur=%lu ms title=%s vol=%u\n",
             static_cast<unsigned long>(s.state.session), phaseName(s.state.phase),
             s.state.route == bobo::svc::PlaybackRoute::Speaker   ? "speaker"
             : s.state.route == bobo::svc::PlaybackRoute::Headset ? "headset"
                                                                  : "none",
             unsigned(s.state.index), unsigned(s.state.count), static_cast<unsigned long>(s.positionMs),
             static_cast<unsigned long>(s.durationMs), s.title, unsigned(SETTINGS.speakerVolume));
}
}  // namespace

// Called from bobo_app_sifli_poll_console() on BoBo's UI loop.
// SiFli-only weight of the 16-level reader faces (U8 follow-up; no shared code: SdCardFontSystem's public
// setReaderInkStyle). The shared default for 4 bpp faces is {Auto hinting, no stem darkening, gamma 1.3}: on the
// board (s3, same page) 4 bpp text carried 3.9 % less ink than the 2-bit faces and its horizontal strokes were 1 px
// at the 50 % level in 53 % of the runs (2-bit: 33 %). The same frame re-quantized with gamma 0.85 (no other
// change) has the 2-bit text's weight at 50 %: 85,543 px vs 84,409, 1-px horizontal strokes 32.6 % vs 33.3 %
// (stroke statistics of a test page). BOBO_SIFLI_READER_INK_STYLE selects at build time:
//   0  the shared default (what v1608 showed on the board)
//   1  FreeType emboldening: stem darkening on (the 2-bit faces' outline treatment), linear ramp (gamma 1.0)
//   2  darker curve: gamma 0.85, no stem darkening - the default
// Applied once, on the first UI loop pass: bobo_app_begin() goes Home first, so no reader page is drawn before
// it (a reader face already loaded drops its glyphs and re-rasterizes them on the next page). Only the 4 bpp
// faces read the style (TtfEpdFont::renderOptionsFor: 2-bit faces always use stem darkening + fixed thresholds);
// advances come from linearHoriAdvance, so line and page breaks - and the user's reading position - do not move.
// `bobo_media ink <dark> <gamma%>` changes it live (RAM only, until the next restart).
#ifndef BOBO_SIFLI_READER_INK_STYLE
#define BOBO_SIFLI_READER_INK_STYLE 2
#endif
#if BOBO_SIFLI_READER_INK_STYLE
static void applyReaderInkStyle() {
  TtfEpdFont::InkStyle s = sdFontSystem.readerInkStyle();
  s.stemDarkening = BOBO_SIFLI_READER_INK_STYLE == 1;
  s.lo = 0.0f;
  s.hi = 1.0f;
  s.gamma = BOBO_SIFLI_READER_INK_STYLE == 1 ? 1.0f : 0.85f;
  RenderLock lock;
  sdFontSystem.setReaderInkStyle(s);
  rt_kprintf("BOBO_MEDIA reader ink style %d: stem_darkening=%d gamma=%d%%\n", BOBO_SIFLI_READER_INK_STYLE,
             s.stemDarkening ? 1 : 0, int(s.gamma * 100 + 0.5f));
}
#endif

void bobo_media_poll_ui() {
#if BOBO_SIFLI_READER_INK_STYLE
  static bool styled = false;
  if (!styled) {
    styled = true;
    applyReaderInkStyle();
  }
#endif
  const int r = g_req.exchange(kNone);
  if (r == kNone) return;
  if (r == kHuabao) {
    inputEdge();
    activityManager.pushActivity(makeUniqueNoThrow<HuabaoActivity>(renderer, mappedInputManager));
    rt_kprintf("BOBO_MEDIA huabao opened at %lu ms\n", static_cast<unsigned long>(rt_tick_get()));
    return;
  }
  if (r == kPicker) {
    inputEdge();
    activityManager.pushActivity(apps::officialmusic::makePicker(renderer, mappedInputManager));
    rt_kprintf("BOBO_MEDIA picker opened at %lu ms\n", static_cast<unsigned long>(rt_tick_get()));
    return;
  }
  if (r == kPickerTap) {
    pickerTap(g_arg);
    return;
  }
  if (r == kPosters) {  // file walking needs the UI loop's stack (tshell's overflowed: BOBO_FAULT, s3 03:31)
    posters();
    return;
  }
  if (r == kInk) {
    {
      TtfEpdFont::InkStyle s = sdFontSystem.readerInkStyle();
      s.stemDarkening = (g_arg & 1) != 0;
      s.gamma = ((g_arg >> 1) & 511) / 100.0f;
      s.lo = ((g_arg >> 10) & 127) / 100.0f;
      s.hi = ((g_arg >> 17) & 127) / 100.0f;
      RenderLock lock;
      sdFontSystem.setReaderInkStyle(s);  // live faces drop their glyphs; the next page re-rasterizes
    }
    fontLine();
    return;
  }
  HuabaoActivity* h = huabao();
  if (!h) {
    rt_kprintf("BOBO_MEDIA huabao: not the current screen\n");
    return;
  }
  bool ok = true;
  using A = HuabaoActivity::Action;
  switch (r) {
    case kHTab:
      ok = tapTarget(h, A::Tab, g_arg);
      break;
    case kHFilter:
      ok = tapTarget(h, A::Filter, g_arg);
      break;
    case kHItem:
      ok = tapTarget(h, A::Item, g_arg);
      break;
    case kHInfo:
      ok = tapTarget(h, A::ToggleInfo, -1);
      break;
    case kHClose:
      ok = tapTarget(h, A::Close, -1);
      break;
    default:
      break;
  }
  rt_kprintf("BOBO_MEDIA huabao %s at %lu ms\n", ok ? "done" : "NO SUCH TARGET",
             static_cast<unsigned long>(rt_tick_get()));
  huabaoState(h);
}

static int bobo_media(int argc, char** argv) {
  const char* what = argc > 1 ? argv[1] : "";
  const int a2 = argc > 2 ? atoi(argv[2]) : 0;
  if (!strcmp(what, "posters")) {
    g_req.store(kPosters);
  } else if (!strcmp(what, "huabao")) {
    const char* sub = argc > 2 ? argv[2] : "";
    g_arg = argc > 3 ? atoi(argv[3]) : 0;
    g_req.store(!*sub                    ? kHuabao
                : !strcmp(sub, "tab")    ? kHTab
                : !strcmp(sub, "filter") ? kHFilter
                : !strcmp(sub, "item")   ? kHItem
                : !strcmp(sub, "info")   ? kHInfo
                : !strcmp(sub, "close")  ? kHClose
                                         : kHState);
  } else if (!strcmp(what, "hist")) {
    if (argc >= 6)
      hist(atoi(argv[2]), atoi(argv[3]), atoi(argv[4]), atoi(argv[5]));
    else
      hist(0, 0, 1 << 14, 1 << 14);
  } else if (!strcmp(what, "picker")) {
    g_req.store(kPicker);
  } else if (!strcmp(what, "pickertap") && argc > 2) {
    g_arg = a2;
    g_req.store(kPickerTap);
  } else if (!strcmp(what, "choosertap") && argc > 2) {
    // The official music app's first screen (app-sdk/apps/music/src/main.c choose_player): rows of px(88) from
    // bobo_draw_header()'s bottom + px(24); px(n) = n * 5 / 4 on a screen wider than 600.
    const auto& m = UITheme::getInstance().getMetrics();
    const int px24 = 24 * 5 / 4, px88 = 88 * 5 / 4;
    const int y = m.topPadding + m.headerHeight + px24 + px88 * a2 + px88 / 2, x = renderer.getScreenWidth() / 2;
    rt_kprintf("BOBO_MEDIA choosertap row=%d -> tap %d,%d\n", a2, x, y);
    bobo_shell_inject_tap(x, y);
  } else if (!strcmp(what, "font")) {
    fontLine();
  } else if (!strcmp(what, "ink") && argc > 3) {
    // bobo_media ink <stem_darkening 0|1> <gamma %> [lo %] [hi %]: the 16-level faces' coverage -> ink ramp, RAM only
    const auto& cur = sdFontSystem.readerInkStyle();
    const int lo = argc > 4 ? std::clamp(atoi(argv[4]), 0, 100) : int(cur.lo * 100 + 0.5f);
    const int hi = argc > 5 ? std::clamp(atoi(argv[5]), 0, 100) : int(cur.hi * 100 + 0.5f);
    g_arg = (atoi(argv[2]) != 0 ? 1 : 0) | (std::clamp(atoi(argv[3]), 50, 300) << 1) | (lo << 10) | (hi << 17);
    g_req.store(kInk);
  } else if (!strcmp(what, "pickerfind") && argc > 2) {
    pickerFind(argv[2]);
  } else if (!strcmp(what, "np")) {
    np();
  } else if (!strcmp(what, "npstop")) {
    const auto s = bobo::audio::playback::snapshot();
    const auto rc = s.state.session ? bobo::audio::playback::systemControl(s.state.session, bobo::svc::PlaybackCommand::Stop)
                                    : bobo::svc::Result::NotFound;
    rt_kprintf("BOBO_MEDIA npstop session=%lu rc=%d\n", static_cast<unsigned long>(s.state.session), int(rc));
    np();
  } else if (!strcmp(what, "vol")) {
    if (argc > 2 && !strcmp(argv[2], "restore")) {
      if (g_volBefore1) SETTINGS.speakerVolume = static_cast<uint8_t>(g_volBefore1 - 1);
      g_volBefore1 = 0;
    } else if (argc > 2) {
      if (!g_volBefore1) g_volBefore1 = SETTINGS.speakerVolume + 1;
      SETTINGS.speakerVolume = static_cast<uint8_t>(std::clamp(a2, 0, 100));
    }
    rt_kprintf("BOBO_MEDIA vol speakerVolume=%u (before the first change: %d; RAM only)\n",
               unsigned(SETTINGS.speakerVolume), g_volBefore1 - 1);
  } else {
    rt_kprintf(
        "usage: bobo_media posters | huabao [tab|filter|item <n>|info|close|state] | hist [x y w h] | picker | "
        "pickertap <row> | pickerfind <name> | choosertap <row> | np | npstop | vol [n|restore] | font | ink <dark> <gamma%> [lo%] [hi%]\n");
  }
  return 0;
}
MSH_CMD_EXPORT(bobo_media, SF-MEDIA: posters / huabao / hist / picker / np / vol);
