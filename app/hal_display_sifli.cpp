// bobo-sifli (SF-M6): SiFli implementation of lib/hal/HalDisplay.h (portable since feature/port fb83b0c9; the
// ESP32 one is lib/hal/HalDisplay.cpp over FreeInkDisplay) on the bobo::display SiFli backend
// (hal/sifli/display.cpp). Replaces SF-M5's shadow HalDisplay.h (shim/port).
//
// Frame: the backend's Mono1 frame, panel-native 1216 x 684, 152 B/row, MSB first, 1 = white - the 4.7"
// EPDiy geometry, so GfxRenderer's Portrait gives the upright 684 x 1216 page.
// RefreshMode -> Waveform (the mapping 06c52b11 leaves to this file):
//   FULL_REFRESH -> Full (GC16), HALF_REFRESH -> Half (GC16: the periodic ghost clean), FAST_REFRESH -> Ui
//   (DU on the 1-bit frame: lossless for black/white content, 20 frames, only the changed rows).
// displayBuffer() passes no rectangles: the backend diffs the frame against the last one shown (Mono1 ~3 ms;
// rectangles in the HAL interface are an open request).
#include <HalDisplay.h>
#include <bobo/display.h>
#include <bobo/mem.h>
#include <bobo/os.h>
#include <rtthread.h>

#include <cstdio>
#include <cstring>

#include "bobo_app_sifli.h"
#include "ghost_layers.h"
#include "sifli_hal.h"

HalDisplay display;

namespace {
uint32_t g_lastInputAt = 0;
uint32_t g_idleParkMs = 0;
uint32_t g_sleepSettleMs = 0;
uint8_t* g_frame = nullptr;
bool g_lent = false;
bool g_inverted = false;
bool g_forceFull = false;
bool g_basePending = false;  // a grey page's B/W base is stashed, its grey pass not shown yet (16-level text)
// Raw input edges since the last reported refresh (bobo_app_sifli.cpp): the first (key press / touch-down - what
// screens that act on the press edge react to) and the latest (key release / touch-up - taps act there).
volatile uint32_t g_evFirst = 0, g_evMs = 0;
const char* volatile g_evFirstWhat = "";
const char* volatile g_evWhat = "";

long since(uint32_t t, uint32_t base) { return t ? static_cast<long>(t - base) : -1; }

// One line per interaction refresh: phases from the input edge (rt_tick_get() ms, same clock as Event::tMs).
void reportLatency(uint32_t renderStart) {
  const uint32_t ev = g_evMs, first = g_evFirst;
  if (!ev) return;
  g_evMs = g_evFirst = 0;
  const auto tl = bobo::display::sifli::lastTimeline();
  if (!tl.visible || tl.visible - ev > 3000u) return;
  const uint32_t panelStart = tl.earlyPower ? tl.earlyPower : tl.powerOnStart ? tl.powerOnStart : tl.scanStart;
  rt_kprintf(
      "BOBO_LAT src=%s ev->display_call=%ld ev->panel_start=%ld ev->submit=%ld ev->scan_start=%ld ev->visible=%ld "
      "diff_us=%lu copy_ms=%ld prep_ms=%ld boxes=%u px=%lu req=%s drv=%s first=%s first->visible=%ld\n",
      g_evWhat, since(renderStart, ev), since(panelStart, ev), since(tl.submitStart, ev), since(tl.scanStart, ev),
      since(tl.visible, ev), static_cast<unsigned long>(tl.diffUs),
      tl.copied && tl.lastChunk ? static_cast<long>(tl.copied - tl.lastChunk) : -1L,
      tl.prepared && tl.copied ? static_cast<long>(tl.prepared - tl.copied) : -1L, static_cast<unsigned>(tl.boxes),
      static_cast<unsigned long>(tl.pixels), tl.drawMode, bobo::display::sifli::lastDriverMode(), g_evFirstWhat,
      since(tl.visible, first));
}

bobo::display::Waveform waveformFor(HalDisplay::RefreshMode mode) {
  switch (mode) {
    case HalDisplay::FULL_REFRESH:
      return bobo::display::Waveform::Full;
    case HalDisplay::HALF_REFRESH:
      return bobo::display::Waveform::Half;
    default:
      return bobo::display::Waveform::Ui;
  }
}

// The 1-bit frame with inversion applied for the panel (FreeInkDisplay inverts while sending; here the frame is
// the scan source, so invert in place around the submit).
void invertFrame() {
  uint32_t* p = reinterpret_cast<uint32_t*>(g_frame);
  for (uint32_t i = 0; i < HalDisplay::BUFFER_SIZE / 4; ++i) p[i] = ~p[i];
}

// 16-level text (below): a grey page is on the glass and 1-bit refreshes are merged over it.
bool g_greyUnder = false;
bool g_lastBwValid = false;  // g_bwBase holds the 1-bit frame of the last merged refresh
// hint: an overlay push (displayBufferAsync); foreign: drawn by another screen than the grey page's (the arc menu).
bool showOverGrey(uint32_t renderStart, bool hint, bool foreign);

// ---- U-08: greys another screen left on the glass ----------------------------------------------------------------
// The reader's page goes out as a 16-level Gray4 refresh (ink4 / overlay). A screen opened from it (font manager,
// bookmarks ...) or over it (the control center) draws a 1-bit FAST frame, which here became either
//  (a) the merge over the grey page (showOverGrey, < 1/3 of the bytes changed - the control center sheet, a sparse
//      list page): pixels whose 1-bit value equals the reader page's keep the page's GREYS, i.e. every anti-aliased
//      edge pixel (ink < 5 is white in the 1-bit page) under the new screen's white stays grey -> the page shows
//      through; or
//  (b) a whole-frame DU (INPUT) of the 1-bit frame: DU drives grey -> black/white with visible residue.
// Both left the "ghost" of the page. Now: the first refresh drawn by a different activity than the one that put the
// greys there is one whole-frame GC16 (the clearing waveform), and the grey page is dropped.
// A screen is identified by the activity stack's depth and the name of the one in front (a push or a replace changes
// at least one of them; the reader's own toolbar / menu / page turns change neither).
bool g_panelGrey = false;  // greys went on the glass since the last whole-frame GC16
// USERFIX2 system-wide text AA (HalDisplay::INK4_WAVE_UI): the greys on the glass are an ordinary screen's ink4 page.
// Another ordinary screen's ink4 page over them is a page turn (GL16_FAST), not a screen leaving its greys.
bool g_greyFromUi = false;
unsigned g_greyOwnerDepth = 0;
char g_greyOwnerName[24] = "?";  // the screen that put them there
bool g_ghostClean = true;        // bobo_disp ghost 0|1
bool g_ghostLogged = false;      // the decision for the screen below was logged
unsigned g_ghostLoggedDepth = 0;
char g_ghostLoggedName[24] = "";

// Screens that cover the grey page only to put it back themselves (the thumb-arc menu restores its saved frame
// with a FAST refresh and asks for GC16 itself when its Refresh item is chosen).
bool keepsGreyPage(const char* name) { return !strcmp(name, "ArcMenu"); }

const char* reqName(HalDisplay::RefreshMode mode) {
  return mode == HalDisplay::FULL_REFRESH ? "FULL" : mode == HalDisplay::HALF_REFRESH ? "HALF" : "FAST";
}

// ---- U-09: what the glass shows besides the grey page -----------------------------------------------------------
// After a grey page the glass is that page. Chrome the reader draws over it (toolbar, panels, dialogs: the layered
// merge, showOverGrey below), the arc menu, or another screen's frames then put black/white content there, driven by
// DU (or GL16_FAST). Board v1940: the toolbar went on with DU (path=merge drv=INPUT_DU), its close re-rendered the
// page as ink4 GL16_FAST over it - GL16_FAST does not clear what DU drew, the toolbar's outline stayed; the same when
// the reader came back from the control center. So the refresh that puts the grey page back over such content is ONE
// GC16: over the area that held it (the overlay rectangles, when the page outside them is unchanged) or the whole
// frame. Page turns (an ink4 page over the ink4 page before it) stay GL16_FAST. Log: BOBO_GHOST overlay_close.
bool g_ovClean = true;  // bobo_disp ovclean 0|1
bool g_dirty = false;   // the glass holds something else than the last grey page ...
bool g_dirtyWhole = false;  // ... anywhere, or only inside g_dirtyRects (native, 8-pixel aligned)
bobo::ghost::Rect g_dirtyRects[bobo::ghost::kMaxRects];
int g_dirtyN = 0;
char g_dirtyWhy[24] = "";
bool g_overlayHint = false;  // displayBufferAsync() -> displayBuffer(): the reader's pushOverlayRefresh() (chrome)

void noteDirtyWhy(const char* why) {
  if (!g_dirtyWhy[0]) snprintf(g_dirtyWhy, sizeof(g_dirtyWhy), "%s", why);
}
void markDirtyWhole(const char* why) {
  noteDirtyWhy(why);
  g_dirty = g_dirtyWhole = true;
}
void markDirtyRects(const bobo::ghost::Rect* r, int n, const char* why) {
  if (n <= 0) return;
  noteDirtyWhy(why);
  g_dirty = true;
  if (g_dirtyWhole) return;
  bobo::ghost::Rect all[2 * bobo::ghost::kMaxRects];
  int k = 0;
  for (int i = 0; i < g_dirtyN; ++i) all[k++] = g_dirtyRects[i];
  for (int i = 0; i < n; ++i) all[k++] = bobo::ghost::groupAligned(r[i]);
  g_dirtyN = bobo::ghost::mergeRects(all, k, bobo::ghost::kMaxRects);
  memcpy(g_dirtyRects, all, sizeof(all[0]) * static_cast<size_t>(g_dirtyN));
}
void clearDirty() {
  g_dirty = g_dirtyWhole = false;
  g_dirtyN = 0;
  g_dirtyWhy[0] = 0;
}

// Native rectangles as the reader's portrait x,y,wxh (bobo_tap coordinates: portrait x = 683 - native row,
// portrait y = native x); at most 4, then +n.
void fmtRects(char* out, size_t cap, const bobo::ghost::Rect* r, int n) {
  size_t p = 0;
  out[0] = 0;
  if (n <= 0) {
    snprintf(out, cap, "-");
    return;
  }
  for (int i = 0; i < n && i < 4 && p + 1 < cap; ++i) {
    const int w = snprintf(out + p, cap - p, "%s%d,%d,%dx%d", i ? ";" : "", HalDisplay::DISPLAY_HEIGHT - 1 - r[i].y1,
                           r[i].x0, r[i].height(), r[i].width());
    if (w < 0) break;
    p += static_cast<size_t>(w);
  }
  if (n > 4 && p + 1 < cap) snprintf(out + p, cap - p, ";+%d", n - 4);
}
void fmtDirty(char* out, size_t cap) {
  if (!g_dirty)
    snprintf(out, cap, "-");
  else if (g_dirtyWhole)
    snprintf(out, cap, "whole");
  else
    fmtRects(out, cap, g_dirtyRects, g_dirtyN);
}

// The screen in front (bobo::app_sifli::currentScreen; try-locks the render lock).
struct Screen {
  bool known = false;
  unsigned depth = 0;
  char name[24] = "?";
};
Screen screenNow() {
  Screen s;
  s.known = bobo::app_sifli::currentScreen(&s.depth, s.name, sizeof(s.name));
  if (!s.known) snprintf(s.name, sizeof(s.name), "?");
  return s;
}

// A grey refresh just went on the glass: remember whose screen it is.
void noteGreyOnGlass(const Screen& s) {
  g_panelGrey = true;
  g_ghostLogged = false;
  if (s.known) {
    g_greyOwnerDepth = s.depth;
    memcpy(g_greyOwnerName, s.name, sizeof(g_greyOwnerName));
  }
}

// Who draws, relative to the screen whose greys are on the glass: NoGrey (none there), Same (its toolbar, menus,
// page turns), Keeper (the arc menu: puts the page back itself), Other, Unknown (render lock busy).
enum class Who : uint8_t { NoGrey, Same, Keeper, Other, Unknown };

// U-08: *upgrade = this refresh leaves the screen that holds greys on the glass and must be a whole-frame GC16.
// Logs the decision once per screen (repeated FAST refreshes of an exempt screen do not repeat it). U-09: another
// screen's frame is content the next grey page must clear (dirty, whole).
Who whoDraws(HalDisplay::RefreshMode mode, const Screen& s, bool* upgrade) {
  *upgrade = false;
  if (!g_panelGrey) return Who::NoGrey;
  if (s.known && s.depth == g_greyOwnerDepth && !strcmp(s.name, g_greyOwnerName)) return Who::Same;
  const bool keeper = s.known && keepsGreyPage(s.name);
  *upgrade = s.known && !keeper && g_ghostClean;
  if (s.known && !keeper) markDirtyWhole(s.name);
  if (!g_ghostLogged || s.depth != g_ghostLoggedDepth || strcmp(s.name, g_ghostLoggedName)) {
    g_ghostLogged = true;
    g_ghostLoggedDepth = s.depth;
    memcpy(g_ghostLoggedName, s.name, sizeof(g_ghostLoggedName));
    if (*upgrade)
      rt_kprintf("BOBO_GHOST leave=%s to=%s depth=%u->%u grey=1 req=%s -> GC16 full\n", g_greyOwnerName, s.name,
                 g_greyOwnerDepth, s.depth, reqName(mode));
    else
      rt_kprintf("BOBO_GHOST leave=%s to=%s depth=%u->%u grey=1 req=%s -> kept (%s)\n", g_greyOwnerName, s.name,
                 g_greyOwnerDepth, s.depth, reqName(mode),
                 !s.known ? "render lock busy: activity unknown"
                 : keeper ? "overlay restores the page itself"
                          : "bobo_disp ghost 0");
  }
  return !s.known ? Who::Unknown : keeper ? Who::Keeper : Who::Other;
}

bool leavingGreyScreen(HalDisplay::RefreshMode mode) {
  if (!g_panelGrey) return false;
  bool upgrade = false;
  whoDraws(mode, screenNow(), &upgrade);
  return upgrade;
}
}  // namespace

namespace bobo::app_sifli {
void noteInputEdge(const input::Event& e) {
  // An edge whose refresh never came (frame unchanged, refresh skipped) does not start the next measurement.
  const bool firstEdge = g_evFirst == 0 || e.tMs - g_evFirst > 1500u;
  g_evMs = e.tMs;
  if (firstEdge) g_evFirst = e.tMs;
  g_evWhat = e.kind == input::Kind::Key ? (e.action == input::Action::Press ? "key-down" : "key-up")
                                         : (e.action == input::Action::Down ? "touch-down" : "touch-up");
  if (e.flags & input::kInjected) g_evWhat = e.kind == input::Kind::Key ? "key(injected)" : "touch(injected)";
  if (firstEdge) g_evFirstWhat = g_evWhat;
}
void forceFullNextRefresh() { g_forceFull = true; }
void setGhostClean(bool on) { g_ghostClean = on; }
bool ghostClean() { return g_ghostClean; }
void setOverlayClean(bool on) { g_ovClean = on; }
bool overlayClean() { return g_ovClean; }
void overlayDirty(char* out, unsigned cap) {
  char d[96];
  fmtDirty(d, sizeof(d));
  snprintf(out, cap, "%s%s%s", d, g_dirtyWhy[0] ? " why=" : "", g_dirtyWhy);
}
}  // namespace bobo::app_sifli

HalDisplay::HalDisplay() = default;
HalDisplay::~HalDisplay() = default;

HalDisplay::Controller HalDisplay::getController() const { return Controller::E0470A03; }

HalDisplay::GrayscaleCapabilities HalDisplay::grayscaleCapabilities(GrayscaleMode mode) const {
  // Reader text AA, interim (path a): the overlay masks are composited with the B/W base
  // into the Gray4 frame and shown with ONE GL16_FAST refresh (displayGrayBuffer below). Absolute / Direct
  // (UC8279 image planes) are not offered: image pages use the overlay too.
  GrayscaleCapabilities c;
  if (mode == GrayscaleMode::Overlay) {
    c.encoding = GrayscaleEncoding::OverlayMasks;
    c.base = GrayscaleBase::Separate;  // the base is stashed, not shown (see displayGrayscaleBase)
    c.stripUploads = false;            // whole planes: 3 page renders (B/W, LSB, MSB), no 80-row bands
    c.asyncBase = false;
    c.stagingWhileBusy = true;         // plane copies are PSRAM memcpys, no panel traffic
  }
  return c;
}

void HalDisplay::begin(bool seamless) {
  if (!panelMutex_) panelMutex_ = bobo::os::rmutex_create();
  bobo::display::begin(seamless);
  g_frame = bobo::display::frame(bobo::display::Format::Mono1).pixels;
  asleep_ = false;
  g_greyUnder = g_lastBwValid = false;
  g_panelGrey = false;  // the first refresh after begin() is a whole-frame GC16 (backend: fresh)
  markDirtyWhole("begin");  // U-09: whatever the screens before the first grey page draw is not that page
}

void HalDisplay::clearScreen(uint8_t color) const {
  if (g_frame) memset(g_frame, color, BUFFER_SIZE);
}

void HalDisplay::drawImage(const uint8_t* imageData, uint16_t x, uint16_t y, uint16_t w, uint16_t h, bool) const {
  if (!g_frame || !imageData) return;
  const uint16_t wb = static_cast<uint16_t>((w + 7) / 8);
  const uint16_t xb = static_cast<uint16_t>(x / 8);
  if (xb >= DISPLAY_WIDTH_BYTES) return;
  const uint16_t n = static_cast<uint16_t>(xb + wb <= DISPLAY_WIDTH_BYTES ? wb : DISPLAY_WIDTH_BYTES - xb);
  for (uint16_t r = 0; r < h && y + r < DISPLAY_HEIGHT; ++r)
    memcpy(g_frame + (y + r) * DISPLAY_WIDTH_BYTES + xb, imageData + r * wb, n);
}

void HalDisplay::drawImageTransparent(const uint8_t* imageData, uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                                      bool) const {
  if (!g_frame || !imageData) return;
  const uint16_t wb = static_cast<uint16_t>((w + 7) / 8);
  for (uint16_t r = 0; r < h && y + r < DISPLAY_HEIGHT; ++r)
    for (uint16_t b = 0; b < wb && x / 8 + b < DISPLAY_WIDTH_BYTES; ++b)
      g_frame[(y + r) * DISPLAY_WIDTH_BYTES + x / 8 + b] &= imageData[r * wb + b];  // black (0) bits only
}

void HalDisplay::displayBuffer(RefreshMode mode, bool turnOffScreen) {
  if (asleep_ || g_lent) return;
  const bool hint = g_overlayHint;  // U-09: displayBufferAsync() routed the reader's chrome push here
  g_overlayHint = false;
  // U-08 (before the panel lock: currentScreen() try-locks the render lock)
  bool ghost = false;
  const Who who = g_panelGrey ? whoDraws(mode, screenNow(), &ghost) : Who::NoGrey;
  bobo::os::rmutex_lock(panelMutex_);
  g_basePending = false;  // a stashed grey base (16-level text, below) is superseded by this page
  const uint32_t renderStart = rt_tick_get();
  if (ghost) {
    // U-08: no merge over the page being left, no DU: every pixel driven by GC16.
    g_forceFull = true;
    g_greyUnder = false;
    bobo::display::sifli::forceWholeNext();
  }
  if (g_greyUnder) {
    // A grey page is on the glass: a FAST refresh is layered over it (U-09, showOverGrey: the chrome's area shows the
    // 1-bit frame, the rest keeps the page's greys); HALF/FULL repaint it all.
    if (mode == FAST_REFRESH && !g_forceFull && !g_inverted &&
        showOverGrey(renderStart, hint, who == Who::Keeper || who == Who::Other)) {
      noteRefresh();
      bobo::os::rmutex_unlock(panelMutex_);
      return;
    }
    g_greyUnder = false;
  }
  // U-09: a 1-bit frame replaces the picture. Only the grey screen's own page-like frames (a quick-turn page, a
  // message page: synchronous, not a chrome push) leave the next grey page on GL16_FAST.
  if (who != Who::Same || hint) markDirtyWhole(hint ? "chrome(1-bit)" : "1-bit");
  g_lastBwValid = false;
  bobo::display::frame(bobo::display::Format::Mono1);  // the frame GfxRenderer draws is the one shown
  if (g_inverted) invertFrame();
  const bobo::display::Waveform w = g_forceFull ? bobo::display::Waveform::Full : waveformFor(mode);
  g_forceFull = false;
  bobo::display::submit(w, nullptr, 0, true, turnOffScreen);
  if (g_inverted) invertFrame();
  if (w == bobo::display::Waveform::Full || w == bobo::display::Waveform::Half) {
    const auto tl = bobo::display::sifli::lastTimeline();
    // A GC16 of the whole frame cleared every grey (a row-diffed GC16 only its changed rows).
    if (tl.pixels >= static_cast<uint32_t>(DISPLAY_WIDTH) * DISPLAY_HEIGHT) {
      g_panelGrey = false;
      g_ghostLogged = false;
      // U-09: the grey screen itself (or the arc menu's Refresh) cleaned the whole glass: nothing left to clear.
      if (who == Who::Same || who == Who::Keeper) clearDirty();
    }
    if (ghost) {
      rt_kprintf("BOBO_COMMIT what=ghost_clean policy=%s rects=0 boxes=%u px=%lu req=%s drv=%s submit_ms=%lu "
                 "visible_ms=%ld leave=%s\n",
                 bobo::display::sifli::policyName(bobo::display::sifli::submitPolicy()),
                 static_cast<unsigned>(tl.boxes), static_cast<unsigned long>(tl.pixels), tl.drawMode,
                 bobo::display::sifli::lastDriverMode(), static_cast<unsigned long>(tl.returned - tl.submitStart),
                 tl.visible ? static_cast<long>(tl.visible - tl.submitStart) : -1L, g_greyOwnerName);
    }
  }
  reportLatency(renderStart);
  noteRefresh();
  bobo::os::rmutex_unlock(panelMutex_);
}

void HalDisplay::displayBufferAsync(RefreshMode mode) {
  if (asleep_ || g_lent) return;
  // In-place inversion cannot overlap the scan; the grey merge and the U-08 clean are synchronous.
  if (g_inverted || g_greyUnder || leavingGreyScreen(mode)) {
    g_overlayHint = g_greyUnder;  // U-09: the reader's pushOverlayRefresh(): chrome over its own grey page
    displayBuffer(mode);
    return;
  }
  bobo::os::rmutex_lock(panelMutex_);
  markDirtyWhole("1-bit(async)");  // U-09: chrome / another screen's frame: the next grey page clears it
  bobo::display::frame(bobo::display::Format::Mono1);
  bobo::display::submit(waveformFor(mode), nullptr, 0, false);
  noteRefresh();
  bobo::os::rmutex_unlock(panelMutex_);
}

// ARC-MENU: the refresh in flight, not the rails' power-down after it (waitIdle(), up to 4 s: on the board the arc
// menu's open waited ~0.76 s and its close ~4 s here before drawing). settleBeforeSleep() keeps waitIdle().
void HalDisplay::waitRefreshComplete() { bobo::display::sifli::waitScanned(); }
bool HalDisplay::supportsAsyncRefresh() const { return true; }
bool HalDisplay::supportsAsyncGrayscaleBase() const { return false; }

// The TPS65185 rails drop by themselves after every refresh on this board (driver power-down thread).
void HalDisplay::parkIfIdle() { parked_ = true; }
void HalDisplay::setPanelPowerTiming(uint32_t idleParkMs, uint32_t sleepSettleMs) {
  g_idleParkMs = idleParkMs;
  g_sleepSettleMs = sleepSettleMs;
}
uint32_t HalDisplay::idleParkMs() { return g_idleParkMs; }
uint32_t HalDisplay::sleepSettleMs() { return g_sleepSettleMs; }
void HalDisplay::tickIdlePark() {}
void HalDisplay::settleBeforeSleep() { bobo::display::waitIdle(); }
void HalDisplay::noteInput() { g_lastInputAt = bobo::os::now_ms() | 1u; }
uint32_t HalDisplay::lastInputAt() { return g_lastInputAt; }

void HalDisplay::setInverted(bool inverted) { g_inverted = inverted; }
bool HalDisplay::toggleInverted() {
  g_inverted = !g_inverted;
  return g_inverted;
}
bool HalDisplay::isInverted() const { return g_inverted; }

void HalDisplay::deepSleep() {
  bobo::display::sleep();
  asleep_ = true;
  g_greyUnder = g_lastBwValid = false;
}

uint8_t* HalDisplay::getFrameBuffer() const { return g_frame; }

uint8_t* HalDisplay::lendFrameBufferStorage(uint32_t* sizeOut) {
  if (g_lent || !g_frame) return nullptr;
  bobo::display::waitIdle();
  g_lent = true;
  g_greyUnder = g_lastBwValid = false;  // the frame's contents go
  if (sizeOut) *sizeOut = BUFFER_SIZE;
  return g_frame;
}

void HalDisplay::returnFrameBufferStorage() {
  if (!g_lent) return;
  g_lent = false;
  memset(g_frame, 0xFF, BUFFER_SIZE);
}

// ---- 16-level text --------------------------------------------------------------------------------------------
// Both paths end in the same place: the 1-bit frame and the greys composited into the backend's Gray4 frame
// (panel-native, 608 B/row = 4 x the 1-bit row, so 1-bit byte i <-> Gray4 word i), then one refresh:
// FAST -> Waveform::Partial (GL16_FAST), HALF -> Half (GC16), FULL -> Full.
//  (a) grey-plane overlay, the reader's existing AA flow (interim, no shared-code change): displayGrayscaleBase()
//      stashes the B/W page instead of showing it, copyGrayscaleLsb/MsbBuffers() keep the two mask planes,
//      displayGrayBuffer() composites base + masks (dark = LSB, light = MSB only) and refreshes once.
//  (b) ink4 (E-B, feature/port c73f4c01): displayInk4(ink) = black where the 1-bit frame is black, else the grey
//      of the 4 bpp ink canvas; one refresh. The members exist once the snapshot's HalDisplay.h declares them
//      (BOBO_HAL_HAS_INK4, app/SConscript); bobo_ink4 (app/aa_sifli.cpp) measures the same core before that.
class PanelGuard {
 public:
  explicit PanelGuard(HalDisplay& d) : d_(d) { bobo::os::rmutex_lock(d_.panelMutex_); }
  ~PanelGuard() { bobo::os::rmutex_unlock(d_.panelMutex_); }
  PanelGuard(const PanelGuard&) = delete;
  PanelGuard& operator=(const PanelGuard&) = delete;
  bool asleep() const { return d_.asleep_; }
  void noteRefresh() { d_.noteRefresh(); }

 private:
  HalDisplay& d_;
};

namespace {
constexpr uint32_t kGroups = HalDisplay::BUFFER_SIZE;  // 8-pixel groups: one 1-bit byte, one Gray4 word
static_assert(HalDisplay::DISPLAY_WIDTH % 8 == 0, "whole 1-bit bytes per row");

uint32_t g_expand[256];    // 1-bit byte (MSB = leftmost) -> 8 nibbles 0x0 / 0xF, leftmost in the low nibble
uint8_t g_inkToGray[256];  // ink byte (two nibbles) -> the two grey nibbles
uint8_t g_curveBuilt = 0xFF;
uint8_t g_curveOverride = 0xFF;  // bobo_aa curve <n>: forces a curve for both paths (0xFF: the caller's)
uint8_t g_overlayDark = 5, g_overlayLight = 10;
bool g_tablesReady = false;

uint8_t* g_bwBase = nullptr;  // PSRAM: the stashed B/W page of a pending grey page
uint8_t* g_lsb = nullptr;     // PSRAM: overlay masks
uint8_t* g_msb = nullptr;
bool g_grayBypass = false;  // inverted output: the base went out as a B/W refresh, the grey pass is skipped
bool g_lsbValid = false, g_msbValid = false;
HalDisplay::RefreshMode g_baseMode = HalDisplay::FAST_REFRESH;
uint32_t g_tBase = 0, g_tLsb = 0, g_tMsb = 0;
bobo::app_sifli::AaStats g_aa;

// 0: linear (grey = 15 - ink). 1: this panel's curve - linear until a scan of the GL16_FAST ramp says otherwise
// (the 16-grey language page the user approved maps coverage linearly). 2: the 4.7" glass curve (freeink-sdk
// EpdiyDriver kCorrected), for side-by-side comparison only.
uint8_t inkToGrayLevel(uint8_t curve, uint8_t ink) {
  static constexpr uint8_t k47[16] = {15, 13, 10, 9, 8, 8, 7, 6, 6, 5, 4, 4, 3, 2, 1, 0};
  return curve == 2 ? k47[ink & 15] : static_cast<uint8_t>(15 - (ink & 15));
}

void buildTables(uint8_t curve) {
  if (g_curveOverride != 0xFF) curve = g_curveOverride;
  if (!g_tablesReady) {
    for (int b = 0; b < 256; ++b) {
      uint32_t w = 0;
      for (int k = 0; k < 8; ++k)
        if (b & (0x80 >> k)) w |= 0xFu << (4 * k);
      g_expand[b] = w;
    }
    g_tablesReady = true;
  }
  if (curve == g_curveBuilt) return;
  for (int b = 0; b < 256; ++b)
    g_inkToGray[b] = static_cast<uint8_t>(inkToGrayLevel(curve, b & 15) | (inkToGrayLevel(curve, b >> 4) << 4));
  // Overlay masks carry two greys: dark = 2/3 coverage (ink 10), light = 1/3 (ink 5).
  g_overlayDark = inkToGrayLevel(curve, 10);
  g_overlayLight = inkToGrayLevel(curve, 5);
  g_curveBuilt = curve;
}

// The merge over a grey page (showOverGrey, both the layered and the U-08 one) needs only the stashed 1-bit base;
// the two overlay masks are for image pages (displayGrayscaleLsb/Msb). Asked for on their own, a merge no longer
// fails for want of 208 KB it never touches.
bool ensureBwBase() {
  if (!g_bwBase) g_bwBase = static_cast<uint8_t*>(bobo::mem::alloc(HalDisplay::BUFFER_SIZE, bobo::mem::Psram));
  return g_bwBase != nullptr;
}

bool ensurePlanes() {
  if (g_bwBase && g_lsb && g_msb) return true;
  if (!g_bwBase) g_bwBase = static_cast<uint8_t*>(bobo::mem::alloc(HalDisplay::BUFFER_SIZE, bobo::mem::Psram));
  if (!g_lsb) g_lsb = static_cast<uint8_t*>(bobo::mem::alloc(HalDisplay::BUFFER_SIZE, bobo::mem::Psram));
  if (!g_msb) g_msb = static_cast<uint8_t*>(bobo::mem::alloc(HalDisplay::BUFFER_SIZE, bobo::mem::Psram));
  if (g_bwBase && g_lsb && g_msb) return true;
  rt_kprintf("BOBO_AA no PSRAM for the grey planes: B/W page\n");
  return false;
}

__attribute__((optimize("O2"))) uint32_t composeOverlay(const uint8_t* bw, const uint8_t* lsb, const uint8_t* msb,
                                                         uint32_t* g4) {
  const uint32_t dark = g_overlayDark * 0x11111111u, light = g_overlayLight * 0x11111111u;
  uint32_t grey = 0;
  for (uint32_t i = 0; i < kGroups; ++i) {
    uint32_t w = g_expand[bw[i]];
    const uint8_t l = lsb ? lsb[i] : 0, m = msb ? msb[i] : 0;
    if (l | m) {
      const uint32_t d = g_expand[l];                                   // LSB (with or without MSB): dark
      const uint32_t lt = g_expand[static_cast<uint8_t>(m & ~l)];       // MSB only: light
      w = (w & ~(d | lt)) | (d & dark) | (lt & light);
      ++grey;
    }
    g4[i] = w;
  }
  return grey;
}

__attribute__((optimize("O2"))) uint32_t composeInk4(const uint8_t* fb, const uint8_t* ink, uint32_t* g4) {
  uint32_t grey = 0;
  for (uint32_t i = 0; i < kGroups; ++i) {
    uint32_t c;
    memcpy(&c, ink + 4 * i, 4);
    uint32_t w = g_expand[fb[i]];
    if (c) {
      w &= static_cast<uint32_t>(g_inkToGray[c & 0xFF]) | (static_cast<uint32_t>(g_inkToGray[(c >> 8) & 0xFF]) << 8) |
           (static_cast<uint32_t>(g_inkToGray[(c >> 16) & 0xFF]) << 16) |
           (static_cast<uint32_t>(g_inkToGray[c >> 24]) << 24);
      ++grey;
    }
    g4[i] = w;
  }
  return grey;
}

// ---- SF-DISP: fused passes ----
// The overlay/ink4 compose and the merge over a grey page write the Gray4 frame; the backend then diffed that frame
// row by row against its shadow (12.7-13.8 ms on every grey refresh) to find the boxes to send. Fused: when the Gray4
// frame still holds this file's last refresh of it (nobody else took it since: gray4Lends()), the writer compares
// each new word with the word it replaces, writes only the changed ones and hands over the same boxes the row diff
// would find (bobo::display::sifli::submitSynced; Boxes groups rows exactly like diffRows); the backend's shadow is
// then marked stale (its next own row diff takes the whole frame instead). The merge visits only the bytes whose
// 1-bit value changed since the refresh before. Same frame, same boxes -> the same refresh (v1506 board session s1:
// frame CRCs equal). bobo_disp fused 0 = the separate diff again (A/B on one image).
bool g_fused = true;
// SF-DISP: HalDisplay::supportsInk4() (bobo_disp ink4 0|1; the reader asks per page). SF-MEDIA (U8, user
// 11-23 「阅读状态下不支持 16 灰阶」): on by default - the reader's text pages go out in one 16-level pass with
// 16-level faces (bobo-firmware SdCardFontSystem, BOBO_DISPLAY_INK4), and 画报's full-screen preview uses it (U6).
bool g_ink4 = true;
uint32_t g_myLends = 0;   // gray4Lends() right after this file's own frame(Gray4)
constexpr int kRowGroups = HalDisplay::DISPLAY_WIDTH_BYTES;  // 8-pixel groups per native row
constexpr int kRows = HalDisplay::DISPLAY_HEIGHT;

struct Boxes {
  static constexpr int kMax = 16, kGap = 16;  // = the backend's kMaxBoxes / kRowGap (diffRows)
  bobo::display::Rect r[kMax];
  int n = 0;
  bool open = false;
  int r0 = 0, r1 = 0, c0 = 0, c1 = 0, last = -1000;
  void addRow(int row, int a, int b) {  // a..b: changed 8-pixel groups of `row`
    if (open && row - last <= kGap) {
      if (a < c0) c0 = a;
      if (b > c1) c1 = b;
      r1 = row;
    } else {
      if (open) push();
      r0 = r1 = row;
      c0 = a;
      c1 = b;
      open = true;
    }
    last = row;
  }
  void finish() {
    if (open) push();
    open = false;
  }
  void push() {
    bobo::display::Rect x;
    x.x = static_cast<int16_t>(c0 * 8);
    x.y = static_cast<int16_t>(r0);
    x.w = static_cast<int16_t>((c1 - c0 + 1) * 8);
    x.h = static_cast<int16_t>(r1 - r0 + 1);
    if (n < kMax) {
      r[n++] = x;
      return;
    }
    bobo::display::Rect& u = r[kMax - 1];  // as the backend's push(): the last box grows
    const int ux1 = u.x + u.w > x.x + x.w ? u.x + u.w : x.x + x.w;
    const int uy1 = u.y + u.h > x.y + x.h ? u.y + u.h : x.y + x.h;
    u.x = u.x < x.x ? u.x : x.x;
    u.y = u.y < x.y ? u.y : x.y;
    u.w = static_cast<int16_t>(ux1 - u.x);
    u.h = static_cast<int16_t>(uy1 - u.y);
  }
};

// composeOverlay + the row diff: the changed words into g4 and the boxes (g4 = the frame last submitted).
__attribute__((optimize("O2"))) uint32_t composeOverlayFused(const uint8_t* bw, const uint8_t* lsb, const uint8_t* msb,
                                                              uint32_t* g4, Boxes& boxes) {
  const uint32_t dark = g_overlayDark * 0x11111111u, light = g_overlayLight * 0x11111111u;
  uint32_t grey = 0;
  for (int r = 0; r < kRows; ++r) {
    int a = -1, b = -1;
    const uint32_t base = static_cast<uint32_t>(r) * kRowGroups;
    for (int c = 0; c < kRowGroups; ++c) {
      const uint32_t i = base + static_cast<uint32_t>(c);
      uint32_t w = g_expand[bw[i]];
      const uint8_t l = lsb ? lsb[i] : 0, m = msb ? msb[i] : 0;
      if (l | m) {
        const uint32_t d = g_expand[l];
        const uint32_t lt = g_expand[static_cast<uint8_t>(m & ~l)];
        w = (w & ~(d | lt)) | (d & dark) | (lt & light);
        ++grey;
      }
      if (g4[i] != w) {
        g4[i] = w;
        if (a < 0) a = c;
        b = c;
      }
    }
    if (a >= 0) boxes.addRow(r, a, b);
  }
  boxes.finish();
  return grey;
}

// composeInk4 + the row diff (g4 = the frame last submitted).
__attribute__((optimize("O2"))) uint32_t composeInk4Fused(const uint8_t* fb, const uint8_t* ink, uint32_t* g4,
                                                           Boxes& boxes) {
  uint32_t grey = 0;
  for (int r = 0; r < kRows; ++r) {
    int a = -1, b = -1;
    const uint32_t base = static_cast<uint32_t>(r) * kRowGroups;
    for (int col = 0; col < kRowGroups; ++col) {
      const uint32_t i = base + static_cast<uint32_t>(col);
      uint32_t c;
      memcpy(&c, ink + 4 * i, 4);
      uint32_t w = g_expand[fb[i]];
      if (c) {
        w &= static_cast<uint32_t>(g_inkToGray[c & 0xFF]) | (static_cast<uint32_t>(g_inkToGray[(c >> 8) & 0xFF]) << 8) |
             (static_cast<uint32_t>(g_inkToGray[(c >> 16) & 0xFF]) << 16) |
             (static_cast<uint32_t>(g_inkToGray[c >> 24]) << 24);
        ++grey;
      }
      if (g4[i] != w) {
        g4[i] = w;
        if (a < 0) a = col;
        b = col;
      }
    }
    if (a >= 0) boxes.addRow(r, a, b);
  }
  boxes.finish();
  return grey;
}

// ---- the grey page underneath (SF-M7) ----
// After a grey page the glass shows its Gray4 composite; the 1-bit frame GfxRenderer keeps drawing stands for it
// (the reader restores the B/W page into it). A later FAST displayBuffer() - the reader's menu/toolbar opening and
// closing, an image page's base - is merged: where the new 1-bit byte equals the page's 1-bit byte the grey page's
// pixels stay, elsewhere the new black/white pixels go in; one DU on the Gray4 frame (the backend's row diff sends
// only the changed rows; unchanged pixels are not driven). Closing the toolbar therefore brings the greys back.
// U-09: that pixel merge is now bobo_disp layer 0 (showOverGreyU08); by default the frame is layered over the page
// (showOverGrey, app/ghost_layers.h): inside the chrome's rectangles nothing of the page shows.
uint8_t* g_greyPage = nullptr;   // PSRAM: Gray4 copy of the last grey page shown (BUFFER_SIZE * 4 B)
uint8_t* g_greyBase1 = nullptr;  // PSRAM: the 1-bit page it stands for
uint8_t g_inkBlack[256];         // ink byte -> 2 bits: low nibble >= 5 (bit 1), high nibble >= 5 (bit 0)

bool ensureGreyPage() {
  if (!g_greyPage) g_greyPage = static_cast<uint8_t*>(bobo::mem::alloc(4u * HalDisplay::BUFFER_SIZE, bobo::mem::Psram));
  if (!g_greyBase1) g_greyBase1 = static_cast<uint8_t*>(bobo::mem::alloc(HalDisplay::BUFFER_SIZE, bobo::mem::Psram));
  return g_greyPage && g_greyBase1;
}

// ---- U-09: the layered merge (app/ghost_layers.h) ----
// The U-08 merge kept the grey page's pixel wherever the new 1-bit value equalled the page's 1-bit value, so the page
// showed through the chrome (light glyph edges under white, glyph cores under the R2 black bands). Now the frame's
// differences from the 1-bit page give the overlay's rectangles; inside them the glass gets the 1-bit frame, outside
// the grey page, compared with the Gray4 frame on the glass. Log: BOBO_GHOST overlay=...
bool g_layered = true;        // bobo_disp layer 0|1 (0 = the U-08 merge, for an A/B photo)
bool g_layerDu = false;       // bobo_disp layerdu 0|1 (1 = DU even where a changed pixel was grey: faster, residue)
constexpr int kLayerPad = 3;  // px around the covered glyph cores: their anti-aliased edges
void* g_layerWork = nullptr;  // PSRAM: bobo::ghost::workBytes() (836 tiles, 6.7 KB), on first use
bobo::ghost::Rect g_layerRects[bobo::ghost::kMaxRects];
int g_layerN = 0;             // the overlay rectangles on the glass (0: the grey page alone)
bool g_layerChrome = false;   // ... drawn by a chrome push / the arc menu (not a page-like frame)
bool g_mergeFresh = true;     // the glass is the grey page as shown (rememberGreyPage)
int g_mergeMode = -1;         // merge of the refresh before: 1 layered, 0 U-08 (a switch re-composes once, unfused)

bool ensureLayerWork() {
  if (!g_layerWork)
    g_layerWork = bobo::mem::alloc(bobo::ghost::workBytes(HalDisplay::DISPLAY_HEIGHT, HalDisplay::DISPLAY_WIDTH_BYTES),
                                   bobo::mem::Psram);
  return g_layerWork != nullptr;
}

// The grey page just submitted from `g4` is on the glass; `base1` is its 1-bit page.
void rememberGreyPage(const uint8_t* g4, const uint8_t* base1) {
  g_layerN = 0;  // U-09: the glass is that page, no overlay on it
  g_layerChrome = false;
  g_mergeFresh = true;
  if (!g4 || !base1 || !ensureGreyPage()) {
    g_greyUnder = false;
    return;
  }
  memcpy(g_greyPage, g4, 4u * HalDisplay::BUFFER_SIZE);
  if (base1 != g_greyBase1) memcpy(g_greyBase1, base1, HalDisplay::BUFFER_SIZE);
  g_greyUnder = true;
}

// ink4: the 1-bit page the reader re-renders after displayInk4() (HalDisplay ink4 contract) = the frame's
// black pixels plus every glyph pixel with ink >= 5 (GfxRenderer's B/W plane rule, glyphBitmap::draw4 bwMinInk 5).
__attribute__((optimize("O2"))) void inkBase1(const uint8_t* fb, const uint8_t* ink, uint8_t* out) {
  static bool ready = false;
  if (!ready) {
    for (int b = 0; b < 256; ++b) g_inkBlack[b] = static_cast<uint8_t>((((b & 15) >= 5) << 1) | ((b >> 4) >= 5));
    ready = true;
  }
  for (uint32_t i = 0; i < kGroups; ++i) {
    const uint8_t* c = ink + 4 * i;
    const uint8_t m = static_cast<uint8_t>((g_inkBlack[c[0]] << 6) | (g_inkBlack[c[1]] << 4) |
                                           (g_inkBlack[c[2]] << 2) | g_inkBlack[c[3]]);
    out[i] = static_cast<uint8_t>(fb[i] & ~m);
  }
}

// Bytes of the 1-bit frame that differ from the grey page's 1-bit page, and bytes that come back to it (equal to
// the page's 1-bit page now, different in `prev` = the 1-bit frame the glass shows): those get their greys back.
__attribute__((optimize("O2"))) uint32_t changedBytes(const uint8_t* m1, const uint8_t* prev, uint32_t* restored) {
  uint32_t n = 0, back = 0;
  for (uint32_t i = 0; i < kGroups; i += 4) {
    uint32_t a, b, p;
    memcpy(&a, m1 + i, 4);
    memcpy(&b, g_greyBase1 + i, 4);
    memcpy(&p, prev + i, 4);
    const uint32_t d = a ^ b, r = p ^ b;
    if (!(d | r)) continue;
    for (int k = 0; k < 32; k += 8) {
      const bool differs = ((d >> k) & 0xFFu) != 0;
      n += differs;
      back += !differs && ((r >> k) & 0xFFu) != 0;
    }
  }
  *restored = back;
  return n;
}

__attribute__((optimize("O2"))) void mergeOverGrey(const uint8_t* m1, uint32_t* g4) {
  const uint32_t* page = reinterpret_cast<const uint32_t*>(g_greyPage);
  for (uint32_t i = 0; i < kGroups; ++i) {
    const uint8_t d = static_cast<uint8_t>(m1[i] ^ g_greyBase1[i]);
    uint32_t w = page[i];
    if (d) {
      const uint32_t e = g_expand[d];
      w = (w & ~e) | (g_expand[m1[i]] & e);
    }
    g4[i] = w;
  }
}

// SF-DISP: mergeOverGrey + the row diff, visiting only the bytes whose 1-bit value differs from `prev` (the 1-bit
// frame the glass stands for): g4 already holds the merge of `prev` everywhere else (the caller checked that nobody
// else took the Gray4 frame since this file's last refresh of it).
__attribute__((optimize("O2"))) void mergeOverGreyFused(const uint8_t* m1, const uint8_t* prev, uint32_t* g4,
                                                          Boxes& boxes) {
  const uint32_t* page = reinterpret_cast<const uint32_t*>(g_greyPage);
  for (int r = 0; r < kRows; ++r) {
    int a = -1, b = -1;
    const uint32_t base = static_cast<uint32_t>(r) * kRowGroups;
    for (int c = 0; c < kRowGroups; c += 4) {
      uint32_t x, y;
      memcpy(&x, m1 + base + c, 4);
      memcpy(&y, prev + base + c, 4);
      if (x == y) continue;
      for (int k = 0; k < 4; ++k) {
        const uint32_t i = base + static_cast<uint32_t>(c + k);
        if (m1[i] == prev[i]) continue;
        const uint8_t d = static_cast<uint8_t>(m1[i] ^ g_greyBase1[i]);
        uint32_t w = page[i];
        if (d) {
          const uint32_t e = g_expand[d];
          w = (w & ~e) | (g_expand[m1[i]] & e);
        }
        if (g4[i] != w) {
          g4[i] = w;
          if (a < 0) a = c + k;
          b = c + k;
        }
      }
    }
    if (a >= 0) boxes.addRow(r, a, b);
  }
  boxes.finish();
}

bobo::display::Waveform greyWaveform(HalDisplay::RefreshMode mode) {
  if (g_forceFull || mode == HalDisplay::FULL_REFRESH) return bobo::display::Waveform::Full;
  if (mode == HalDisplay::HALF_REFRESH) return bobo::display::Waveform::Half;
  return bobo::display::Waveform::Partial;  // GL16_FAST, not counted toward the platform's periodic GC16
}

// Composite done by `compose` into the Gray4 frame, then one refresh. Caller holds the panel lock.
// Returns the Gray4 frame shown, nullptr when nothing was.
template <typename Compose, typename ComposeFused>
const uint8_t* showGray4(PanelGuard& guard, HalDisplay::RefreshMode mode, uint32_t renderStart, const char* path,
                         Compose compose, ComposeFused composeFused, bool uiFrame = false) {
  const uint32_t ev = g_evMs, first = g_evFirst;
  // U-08: a different screen's grey page over the greys on the glass: one whole-frame GC16. One identity per grey
  // page: it also records whose greys these are (noteGreyOnGlass, below). USERFIX2: an ordinary screen's ink4 page
  // over another ordinary screen's (system-wide text AA, both INK4_WAVE_UI) is a page turn - GL16_FAST, nothing to
  // clear; greys of a book page, 画报 or an image page keep U-08.
  const Screen who = screenNow();
  bool leave = false;
  if (!(uiFrame && g_panelGrey && g_greyFromUi)) whoDraws(mode, who, &leave);
  if (leave) {
    g_forceFull = true;
    bobo::display::sifli::forceWholeNext();
  }
  // U-09: the reader's ink4 page over anything else than its last grey page (its chrome, a dialog, the arc menu,
  // another screen's frames, a 1-bit frame): ONE GC16 (see g_ovClean). Page turns (ink4 over ink4) stay GL16_FAST.
  const bool ink4 = path[0] == 'i';
  const bool clean = ink4 && g_dirty && !leave && g_ovClean;
  char dirty[96] = "";
  if (ink4 && g_dirty && !leave) fmtDirty(dirty, sizeof(dirty));
  // SF-DISP: fused only while the Gray4 frame is still this file's last refresh of it
  const bool fused = g_fused && bobo::display::sifli::gray4Lends() == g_myLends;
  const bool overGray4 = bobo::display::sifli::shownFormat() == bobo::display::Format::Gray4;  // else: whole frame
  const bobo::display::FrameInfo f = bobo::display::frame(bobo::display::Format::Gray4);
  if (!f.pixels) return nullptr;
  g_myLends = bobo::display::sifli::gray4Lends();
  const uint32_t tc = rt_tick_get();
  const uint64_t c0 = bobo::os::now_us();
  Boxes boxes;
  const uint32_t grey = fused ? composeFused(reinterpret_cast<uint32_t*>(f.pixels), boxes)
                              : compose(reinterpret_cast<uint32_t*>(f.pixels));
  // U-09: GC16 over the overlay's area alone when the page outside it did not change (the same page re-rendered:
  // the toolbar / panel closed), else over the whole frame (another page, another screen's frame, untracked).
  bool rectClean = false;
  const char* whole = "";
  if (clean) {
    rectClean = fused && overGray4 && !g_dirtyWhole && g_dirtyN > 0 && g_greyPage &&
                bobo::ghost::equalOutside(reinterpret_cast<const uint32_t*>(f.pixels),
                                          reinterpret_cast<const uint32_t*>(g_greyPage), g_dirtyRects, g_dirtyN, kRows,
                                          kRowGroups);
    whole = g_dirtyWhole        ? "whole"
            : !fused            ? "gray4 frame not trusted"
            : !overGray4        ? "1-bit frame on the glass"
            : g_dirtyN == 0     ? "no area"
            : !rectClean        ? "page changed outside the overlay"
                                : "";
    g_forceFull = true;
    if (!rectClean) bobo::display::sifli::forceWholeNext();
  }
  const uint32_t composeUs = static_cast<uint32_t>(bobo::os::now_us() - c0);
  const bobo::display::Waveform w = greyWaveform(mode);
  g_forceFull = false;
  const uint32_t s0 = rt_tick_get();
  bool ok;
  if (rectClean) {
    bobo::display::Rect rr[bobo::ghost::kMaxRects];
    for (int i = 0; i < g_dirtyN; ++i)
      rr[i] = bobo::display::Rect{g_dirtyRects[i].x0, g_dirtyRects[i].y0,
                                  static_cast<int16_t>(g_dirtyRects[i].width()),
                                  static_cast<int16_t>(g_dirtyRects[i].height())};
    ok = bobo::display::sifli::submitSynced(w, rr, static_cast<size_t>(g_dirtyN), true);
  } else {
    ok = fused ? bobo::display::sifli::submitSynced(w, boxes.r, static_cast<size_t>(boxes.n), true)
               : bobo::display::submit(w, nullptr, 0, true, false);
  }
  if (fused) bobo::display::sifli::markGray4ShadowStale();
  const uint32_t s1 = rt_tick_get();
  const auto tl = bobo::display::sifli::lastTimeline();
  if (ink4 && g_dirty && !leave) {
    if (clean && rectClean) {
      rt_kprintf("BOBO_GHOST overlay_close path=%s why=%s dirty=%s -> GC16 rect=%s boxes=%u px=%lu drv=%s "
                 "visible_ms=%ld ok=%d\n",
                 path, g_dirtyWhy, dirty, dirty, static_cast<unsigned>(tl.boxes), static_cast<unsigned long>(tl.pixels),
                 bobo::display::sifli::lastDriverMode(), tl.visible ? static_cast<long>(tl.visible - s0) : -1L,
                 ok ? 1 : 0);
    } else if (clean) {
      rt_kprintf("BOBO_GHOST overlay_close path=%s why=%s dirty=%s -> GC16 full (%s) px=%lu drv=%s visible_ms=%ld "
                 "ok=%d\n",
                 path, g_dirtyWhy, dirty, whole, static_cast<unsigned long>(tl.pixels),
                 bobo::display::sifli::lastDriverMode(), tl.visible ? static_cast<long>(tl.visible - s0) : -1L,
                 ok ? 1 : 0);
    } else {
      rt_kprintf("BOBO_GHOST overlay_close path=%s why=%s dirty=%s -> kept %s (bobo_disp ovclean 0)\n", path,
                 g_dirtyWhy, dirty, tl.drawMode);
    }
  }
  // U-09: a grey page that went out with GC16 over everything not yet the page (or GL16_FAST with ovclean 0) leaves
  // the glass = that page. The image pages' grey pass (path=overlay) does not count: their base went out before it.
  const bool gc16Whole = (w == bobo::display::Waveform::Full || w == bobo::display::Waveform::Half) &&
                         tl.pixels >= static_cast<uint32_t>(HalDisplay::DISPLAY_WIDTH) * HalDisplay::DISPLAY_HEIGHT;
  if (ok && (rectClean || gc16Whole || (ink4 && !leave))) clearDirty();
  g_aa.lastComposeUs = composeUs;
  g_aa.lastSubmitMs = s1 - s0;
  g_aa.lastGreyGroups = grey;
  g_aa.lastVisibleFromEv = ev && tl.visible ? tl.visible - ev : 0;
  rt_kprintf("BOBO_AA path=%s mode=%s base->lsb=%ld lsb->msb=%ld msb->compose=%ld compose_us=%lu submit->visible=%ld "
             "drv=%s px=%lu grey8=%lu ev->base=%ld ev->visible=%ld first->visible=%ld fused=%d\n",
             path, tl.drawMode, path[0] == 'o' && g_tLsb ? static_cast<long>(g_tLsb - g_tBase) : -1L,
             path[0] == 'o' && g_tMsb && g_tLsb ? static_cast<long>(g_tMsb - g_tLsb) : -1L,
             path[0] == 'o' && g_tMsb ? static_cast<long>(tc - g_tMsb) : -1L,
             static_cast<unsigned long>(composeUs), tl.visible ? static_cast<long>(tl.visible - s0) : -1L,
             bobo::display::sifli::lastDriverMode(), static_cast<unsigned long>(tl.pixels),
             static_cast<unsigned long>(grey), ev ? static_cast<long>(renderStart - ev) : -1L,
             ev && tl.visible ? static_cast<long>(tl.visible - ev) : -1L,
             first && tl.visible ? static_cast<long>(tl.visible - first) : -1L, fused ? 1 : 0);
  reportLatency(renderStart);
  guard.noteRefresh();
  if (ok) {
    noteGreyOnGlass(who);  // U-08: whose greys these are
    g_greyFromUi = uiFrame;
  }
  return ok ? f.pixels : nullptr;
}

// The U-08 merge (bobo_disp layer 0): pixel by pixel against the 1-bit page. Called with the panel lock held.
bool showOverGreyU08(uint32_t renderStart, bool hint) {
  const uint64_t c0 = bobo::os::now_us();
  uint32_t restored = 0;
  const uint32_t changed = changedBytes(g_frame, g_lastBwValid ? g_bwBase : g_greyBase1, &restored);
  // A page-sized change (a page turn without greys, another screen): a plain 1-bit refresh, and the grey page is
  // gone. A text page turn changes ~42% of the bytes; menus and toolbars much less.
  if (changed * 3u > kGroups) return false;
  // SF-DISP: g4 is still this file's last refresh of it unless someone else took the frame since (or the layered
  // merge wrote it: U-09).
  const bool fused = g_fused && (g_mergeFresh || g_mergeMode == 0) && bobo::display::sifli::gray4Lends() == g_myLends;
  g_mergeFresh = false;
  g_mergeMode = 0;
  g_layerN = 0;
  if (hint) markDirtyWhole("chrome(u08)");
  const uint8_t* prev = g_lastBwValid ? g_bwBase : g_greyBase1;
  const bobo::display::FrameInfo f = bobo::display::frame(bobo::display::Format::Gray4);
  if (!f.pixels) return false;
  g_myLends = bobo::display::sifli::gray4Lends();
  Boxes boxes;
  if (fused)
    mergeOverGreyFused(g_frame, prev, reinterpret_cast<uint32_t*>(f.pixels), boxes);
  else
    mergeOverGrey(g_frame, reinterpret_cast<uint32_t*>(f.pixels));
  const uint32_t mergeUs = static_cast<uint32_t>(bobo::os::now_us() - c0);
  const uint32_t ev = g_evMs;
  // Only black/white pixels change: DU. Greys coming back (toolbar closed): GL16_FAST, which DU would quantize.
  if (!restored) bobo::display::sifli::markBinaryDu();
  const uint32_t s0 = rt_tick_get();
  const bobo::display::Waveform wave = restored ? bobo::display::Waveform::Partial : bobo::display::Waveform::Ui;
  if (fused) {
    bobo::display::sifli::submitSynced(wave, boxes.r, static_cast<size_t>(boxes.n), true);
    bobo::display::sifli::markGray4ShadowStale();
  } else {
    bobo::display::submit(wave, nullptr, 0, true, false);
  }
  const auto tl = bobo::display::sifli::lastTimeline();
  // The 1-bit frame just shown is the base of a grey pass that may follow (image pages, displayGrayBuffer).
  memcpy(g_bwBase, g_frame, HalDisplay::BUFFER_SIZE);
  g_lastBwValid = true;
  ++g_aa.mergedRefreshes;
  g_aa.lastMergeUs = mergeUs;
  rt_kprintf("BOBO_AA path=merge changed_bytes=%lu restored_bytes=%lu merge_us=%lu submit->visible=%ld drv=%s px=%lu "
             "ev->visible=%ld fused=%d\n",
             static_cast<unsigned long>(changed), static_cast<unsigned long>(restored), static_cast<unsigned long>(mergeUs),
             tl.visible ? static_cast<long>(tl.visible - s0) : -1L, bobo::display::sifli::lastDriverMode(),
             static_cast<unsigned long>(tl.pixels), ev && tl.visible ? static_cast<long>(tl.visible - ev) : -1L,
             fused ? 1 : 0);
  reportLatency(renderStart);
  return true;
}

// U-09: a FAST 1-bit frame over the grey page, layered (app/ghost_layers.h). Called with the panel lock held
// (displayBuffer). hint: the reader's chrome push (displayBufferAsync); foreign: another screen's frame (the arc
// menu, which puts the page back itself). false: not merged - the caller shows a plain 1-bit frame.
bool showOverGrey(uint32_t renderStart, bool hint, bool foreign) {
  if (!g_frame || !g_greyPage || !g_greyBase1 || !ensureBwBase()) return false;
  if (!g_layered || !ensureLayerWork()) return showOverGreyU08(renderStart, hint);
  namespace gh = bobo::ghost;
  const uint64_t c0 = bobo::os::now_us();
  const gh::Scan scan = gh::scanChanges(g_frame, g_greyBase1, kRows, kRowGroups, g_layerWork);
  // A page-sized change by the page's own screen (a quick-turn page, an image page's base, a message page): a plain
  // 1-bit refresh and the grey page is gone, as before (a text page turn changes ~42 % of the bytes). A chrome push,
  // the arc menu, or any frame while an overlay is up is layered whatever its size: a panel's sheet (72-82 % of the
  // height) took the plain path before, a whole-frame DU over every grey of the page.
  if (!hint && !foreign && g_layerN == 0 && scan.changedBytes * 3u > kGroups) {
    rt_kprintf("BOBO_GHOST overlay=page action=plain changed_bytes=%lu tiles=%lu (page-sized, no overlay up)\n",
               static_cast<unsigned long>(scan.changedBytes), static_cast<unsigned long>(scan.tiles));
    return false;
  }
  gh::Rect cur[gh::kMaxRects];
  const int n = gh::overlayRects(kRows, kRowGroups, kLayerPad, g_layerWork, cur, gh::kMaxRects);
  // SF-DISP: g4 is still this file's last refresh of it unless someone else took the frame since (or the U-08 merge
  // wrote it): only then are the words outside the overlays known to be the page.
  const bool fused = g_fused && (g_mergeFresh || g_mergeMode == 1) && bobo::display::sifli::gray4Lends() == g_myLends;
  const bobo::display::FrameInfo f = bobo::display::frame(bobo::display::Format::Gray4);
  if (!f.pixels) return false;
  g_myLends = bobo::display::sifli::gray4Lends();
  Boxes boxes;
  gh::ComposeStats st;
  gh::composeLayers(g_frame, reinterpret_cast<const uint32_t*>(g_greyPage), cur, n, g_layerRects, g_layerN, !fused,
                    reinterpret_cast<uint32_t*>(f.pixels), kRows, kRowGroups, g_expand, boxes, st);
  boxes.finish();
  const uint32_t mergeUs = static_cast<uint32_t>(bobo::os::now_us() - c0);
  const uint32_t ev = g_evMs;
  // The overlay is gone and its area shows the page again: ONE GC16 there (DU drew the chrome; GL16_FAST would leave
  // its outline), over the rectangles that held chrome since the page went out (+ the ones just closed).
  const bool close = n == 0 && g_layerN > 0 && g_dirty && g_ovClean;
  gh::Rect area[2 * gh::kMaxRects];
  int areaN = 0;
  const bool closeRects = close && fused && !g_dirtyWhole;
  if (closeRects) {
    for (int i = 0; i < g_dirtyN; ++i) area[areaN++] = g_dirtyRects[i];
    for (int i = 0; i < g_layerN; ++i) area[areaN++] = gh::groupAligned(g_layerRects[i]);
    areaN = gh::mergeRects(area, areaN, gh::kMaxRects);
  }
  // Otherwise GL16 whenever a changed pixel is or was grey (DU quantizes greys and leaves residue from them); DU when
  // only black/white pixels change (a cursor, a slider inside the chrome).
  bobo::display::Waveform wave;
  if (close)
    wave = bobo::display::Waveform::Full;
  else if (!fused || st.greyTarget || (st.greySource && !g_layerDu))
    wave = bobo::display::Waveform::Partial;
  else
    wave = bobo::display::Waveform::Ui;
  if (wave == bobo::display::Waveform::Ui) bobo::display::sifli::markBinaryDu();
  if (close && !closeRects) bobo::display::sifli::forceWholeNext();
  const uint32_t s0 = rt_tick_get();
  if (closeRects) {
    bobo::display::Rect rr[gh::kMaxRects];
    for (int i = 0; i < areaN; ++i)
      rr[i] = bobo::display::Rect{area[i].x0, area[i].y0, static_cast<int16_t>(area[i].width()),
                                  static_cast<int16_t>(area[i].height())};
    bobo::display::sifli::submitSynced(wave, rr, static_cast<size_t>(areaN), true);
    bobo::display::sifli::markGray4ShadowStale();
  } else if (fused) {
    bobo::display::sifli::submitSynced(wave, boxes.r, static_cast<size_t>(boxes.n), true);
    bobo::display::sifli::markGray4ShadowStale();
  } else {
    bobo::display::submit(wave, nullptr, 0, true, false);
  }
  const auto tl = bobo::display::sifli::lastTimeline();
  // The 1-bit frame just shown is the base of a grey pass that may follow (image pages, displayGrayBuffer).
  memcpy(g_bwBase, g_frame, HalDisplay::BUFFER_SIZE);
  g_lastBwValid = true;
  ++g_aa.mergedRefreshes;
  g_aa.lastMergeUs = mergeUs;
  rt_kprintf("BOBO_AA path=merge changed_bytes=%lu restored_bytes=%lu merge_us=%lu submit->visible=%ld drv=%s px=%lu "
             "ev->visible=%ld fused=%d\n",
             static_cast<unsigned long>(scan.changedBytes), static_cast<unsigned long>(st.restoredGroups),
             static_cast<unsigned long>(mergeUs), tl.visible ? static_cast<long>(tl.visible - s0) : -1L,
             bobo::display::sifli::lastDriverMode(), static_cast<unsigned long>(tl.pixels),
             ev && tl.visible ? static_cast<long>(tl.visible - ev) : -1L, fused ? 1 : 0);
  char now[96], before[96];
  fmtRects(now, sizeof(now), cur, n);
  fmtRects(before, sizeof(before), g_layerRects, g_layerN);
  const bool same = n == g_layerN && n > 0 && !memcmp(cur, g_layerRects, sizeof(cur[0]) * static_cast<size_t>(n));
  const char* action = close            ? "close"
                       : n && !g_layerN ? "open"
                       : n && same      ? "update"
                       : n              ? "change"
                       : g_layerN       ? "restore"
                                        : "none";
  rt_kprintf("BOBO_GHOST overlay=%s prev=%s action=%s wave=%s changed=%lu restored=%lu grey_src=%d grey_dst=%d "
             "boxes=%u px=%lu merge_us=%lu fused=%d src=%s\n",
             now, before, action, tl.drawMode, static_cast<unsigned long>(st.changedGroups),
             static_cast<unsigned long>(st.restoredGroups), st.greySource ? 1 : 0, st.greyTarget ? 1 : 0,
             static_cast<unsigned>(tl.boxes), static_cast<unsigned long>(tl.pixels), static_cast<unsigned long>(mergeUs),
             fused ? 1 : 0, hint ? "chrome" : foreign ? "other-screen" : "frame");
  if (close) {
    char dirty[96];
    fmtDirty(dirty, sizeof(dirty));
    if (closeRects) fmtRects(dirty, sizeof(dirty), area, areaN);
    rt_kprintf("BOBO_GHOST overlay_close path=merge why=%s -> GC16 %s%s px=%lu drv=%s visible_ms=%ld\n", g_dirtyWhy,
               closeRects ? "rect=" : "full ", closeRects ? dirty : (g_dirtyWhole ? "(whole)" : "(gray4 frame not trusted)"),
               static_cast<unsigned long>(tl.pixels), bobo::display::sifli::lastDriverMode(),
               tl.visible ? static_cast<long>(tl.visible - s0) : -1L);
    clearDirty();
  }
  // U-09: chrome on the glass is content the next grey page must clear (GC16 over its rectangles).
  const bool chrome = hint || foreign || (g_layerN > 0 && g_layerChrome);
  if (n > 0 && chrome) markDirtyRects(cur, n, hint ? "chrome" : foreign ? "other-screen" : "chrome");
  g_layerChrome = n > 0 && chrome;
  memcpy(g_layerRects, cur, sizeof(cur[0]) * static_cast<size_t>(n));
  g_layerN = n;
  g_mergeFresh = false;
  g_mergeMode = 1;
  reportLatency(renderStart);
  return true;
}

void showInk4(HalDisplay& d, const uint8_t* ink, HalDisplay::RefreshMode mode, uint8_t wave) {
  if (!ink || !g_frame) return;
  if (g_inverted) {  // contract: inverted output shows the B/W frame
    d.displayBuffer(mode);
    return;
  }
  // USERFIX2: HalDisplay::INK4_WAVE_UI (0x80) - an ordinary screen's page (system-wide text AA), not a book page.
  const bool ui = (wave & 0x80u) != 0;
  wave = static_cast<uint8_t>(wave & 0x7Fu);
  PanelGuard guard(d);
  if (guard.asleep() || g_lent) return;
  buildTables(static_cast<uint8_t>(wave >> 4));
  g_basePending = false;
  g_lastBwValid = false;
  ++g_aa.ink4Pages;
  const uint8_t* shown = showGray4(
      guard, mode, rt_tick_get(), ui ? "ink4ui" : "ink4", [&](uint32_t* g4) { return composeInk4(g_frame, ink, g4); },
      [&](uint32_t* g4, Boxes& bx) { return composeInk4Fused(g_frame, ink, g4, bx); }, ui);
  // After the glass is updated (off the input->visible path): the page the reader's B/W re-render will stand for.
  if (shown && ensureGreyPage()) {
    inkBase1(g_frame, ink, g_greyBase1);
    rememberGreyPage(shown, g_greyBase1);
  } else {
    g_greyUnder = false;
  }
}
}  // namespace

namespace bobo::app_sifli {
// 2.5.5 MEM4: the display's fixed working memory, taken once at boot (app/bobo_app_sifli.cpp, before the fonts and
// the first book): the Gray4 copy of the grey page (415,872 B), its 1-bit page and the merge base (103,968 B each),
// the layered merge's tile scratch. Taken lazily on the first page / the first toolbar before, they lost to the
// fonts and the book once PSRAM filled up (the 完整版 system font: 'no PSRAM for the grey planes', the toolbar
// fell back to a 1-bit frame and a whole-panel GC16). They are never freed, so taking them early costs nothing
// later and keeps every block whole.
bool reserveDisplayMemory() {
  const bool grey = ensureGreyPage();
  const bool base = ensureBwBase();
  const bool work = ensureLayerWork();
  rt_kprintf("BOBO_MEM display reserve: grey_page=%d base1=%d bw_base=%d layer_work=%d (%u B)\n", g_greyPage ? 1 : 0,
             g_greyBase1 ? 1 : 0, base ? 1 : 0, work ? 1 : 0,
             static_cast<unsigned>((g_greyPage ? 4u * HalDisplay::BUFFER_SIZE : 0) +
                                   (g_greyBase1 ? HalDisplay::BUFFER_SIZE : 0) + (base ? HalDisplay::BUFFER_SIZE : 0) +
                                   (work ? bobo::ghost::workBytes(HalDisplay::DISPLAY_HEIGHT,
                                                                  HalDisplay::DISPLAY_WIDTH_BYTES)
                                         : 0)));
  return grey && base && work;
}

void displayInk4(const uint8_t* ink, HalDisplay::RefreshMode mode, uint8_t wave) { showInk4(::display, ink, mode, wave); }
void setInkCurve(uint8_t curve) {
  g_curveOverride = curve;
  g_curveBuilt = 0xFF;
}
uint8_t inkCurve() { return g_curveOverride == 0xFF ? g_curveBuilt : g_curveOverride; }
AaStats aaStats() { return g_aa; }
void setFusedPasses(bool on) { g_fused = on; }
bool fusedPasses() { return g_fused; }
void setInk4Pages(bool on) { g_ink4 = on; }
bool ink4Pages() { return g_ink4; }
void setLayeredMerge(bool on) { g_layered = on; }
bool layeredMerge() { return g_layered; }
void setLayerDu(bool on) { g_layerDu = on; }
bool layerDu() { return g_layerDu; }
// A stashed base whose grey pass never came (the flow gave up between displayGrayscaleBase() and
// displayGrayBuffer(), e.g. no memory for storeBwBuffer()): show the B/W page it stood for.
void flushOrphanGrayBase(uint32_t nowMs) {
  if (!g_basePending || nowMs - g_tBase < 300u) return;
  g_basePending = false;
  g_lsbValid = g_msbValid = false;
  ++g_aa.orphans;
  rt_kprintf("BOBO_AA orphan base (no grey pass after %lu ms): B/W page\n",
             static_cast<unsigned long>(nowMs - g_tBase));
  if (g_frame && g_bwBase) memcpy(g_frame, g_bwBase, HalDisplay::BUFFER_SIZE);
  ::display.displayBuffer(g_baseMode);
}
}  // namespace bobo::app_sifli

#if BOBO_HAL_HAS_INK4
bool HalDisplay::supportsInk4() const { return g_ink4; }  // SF-DISP: bobo_disp ink4 0|1
void HalDisplay::displayInk4(const uint8_t* ink, RefreshMode mode, uint8_t wave) { showInk4(*this, ink, mode, wave); }
#endif

// The X3 preconditioning waveform has no counterpart: the cleanup page's GC16 (displayBuffer(HALF)) already left
// the glass clean, and its frame (shownMono1()) is the base of the grey pass that follows.
void HalDisplay::preconditionGrayscale() {}
void HalDisplay::preconditionGrayscale(uint16_t, uint16_t, uint16_t, uint16_t) {}

void HalDisplay::displayGrayscaleBase(RefreshMode fallback, bool turnOffScreen) {
  if (asleep_ || g_lent) return;
  g_grayBypass = false;
  if (g_inverted || !ensurePlanes()) {
    displayBuffer(fallback, turnOffScreen);
    g_grayBypass = g_inverted;
    return;
  }
  // Not shown: the grey pass that follows shows base + greys in one refresh.
  bobo::os::rmutex_lock(panelMutex_);
  memcpy(g_bwBase, g_frame, BUFFER_SIZE);
  g_basePending = true;
  g_baseMode = fallback;
  g_lsbValid = g_msbValid = false;
  g_tBase = rt_tick_get();
  g_tLsb = g_tMsb = 0;
  bobo::os::rmutex_unlock(panelMutex_);
}

bool HalDisplay::displayGrayscaleBase(GrayscaleMode mode, RefreshMode fallback, bool turnOffScreen) {
  if (mode == GrayscaleMode::Overlay) {
    displayGrayscaleBase(fallback, turnOffScreen);
    return true;
  }
  displayBuffer(fallback, turnOffScreen);
  return false;
}

void HalDisplay::copyGrayscaleBuffers(const uint8_t* lsbBuffer, const uint8_t* msbBuffer) {
  copyGrayscaleLsbBuffers(lsbBuffer);
  copyGrayscaleMsbBuffers(msbBuffer);
}

void HalDisplay::copyGrayscaleLsbBuffers(const uint8_t* lsbBuffer) {
  if (g_grayBypass || !lsbBuffer || !ensurePlanes()) return;
  memcpy(g_lsb, lsbBuffer, BUFFER_SIZE);
  g_lsbValid = true;
  g_tLsb = rt_tick_get();
}

void HalDisplay::copyGrayscaleMsbBuffers(const uint8_t* msbBuffer) {
  if (g_grayBypass || !msbBuffer || !ensurePlanes()) return;
  memcpy(g_msb, msbBuffer, BUFFER_SIZE);
  g_msbValid = true;
  g_tMsb = rt_tick_get();
}

// X4 rewrites its controller RAM here; this panel keeps no second copy. A base still pending means the flow
// skipped its grey pass: show the page now.
void HalDisplay::cleanupGrayscaleBuffers(const uint8_t* bwBuffer) {
  if (bwBuffer && g_basePending) bobo::app_sifli::flushOrphanGrayBase(g_tBase + 300u);
}

void HalDisplay::displayGrayBuffer(bool) {
  if (asleep_ || g_lent) return;
  if (g_grayBypass) {
    g_grayBypass = false;
    return;
  }
  if (!g_lsbValid && !g_msbValid && !g_basePending) return;
  PanelGuard guard(*this);
  buildTables(1);
  // Base: the stashed page, else the 1-bit frame last shown (image pages and cleanup pages show their base; over
  // a grey page that refresh was merged and its 1-bit frame kept in g_bwBase).
  const uint8_t* base = g_basePending   ? g_bwBase
                        : g_lastBwValid ? g_bwBase
                        : bobo::display::sifli::shownFormat() == bobo::display::Format::Mono1
                            ? bobo::display::sifli::shownMono1()
                            : nullptr;
  if (!base) {
    rt_kprintf("BOBO_AA no base for the grey pass (glass shows Gray4): skipped\n");
    g_lsbValid = g_msbValid = false;
    return;
  }
  const RefreshMode mode = g_basePending ? g_baseMode : FAST_REFRESH;
  const uint32_t start = g_basePending ? g_tBase : rt_tick_get();
  const uint8_t* lsb = g_lsbValid ? g_lsb : nullptr;
  const uint8_t* msb = g_msbValid ? g_msb : nullptr;
  ++g_aa.overlayPages;
  const uint8_t* shown = showGray4(
      guard, mode, start, "overlay", [&](uint32_t* g4) { return composeOverlay(base, lsb, msb, g4); },
      [&](uint32_t* g4, Boxes& bx) { return composeOverlayFused(base, lsb, msb, g4, bx); });
  if (shown)
    rememberGreyPage(shown, base);  // after the glass is updated: off the input->visible path
  else
    g_greyUnder = false;
  g_basePending = false;
  g_lastBwValid = false;
  g_lsbValid = g_msbValid = false;
}

void HalDisplay::writeGrayscalePlaneStrip(bool, const uint8_t*, uint16_t, uint16_t) {}
bool HalDisplay::supportsStripGrayscale() const { return false; }
bool HalDisplay::combinesGrayscaleBase() const { return false; }

uint16_t HalDisplay::getDisplayWidth() const { return DISPLAY_WIDTH; }
uint16_t HalDisplay::getDisplayHeight() const { return DISPLAY_HEIGHT; }
uint16_t HalDisplay::getDisplayWidthBytes() const { return DISPLAY_WIDTH_BYTES; }
uint32_t HalDisplay::getBufferSize() const { return BUFFER_SIZE; }
