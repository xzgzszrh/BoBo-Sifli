// bobo::display (feature/port bobo/display.h, free functions) on the SiFli-EPD-Platform E0470A03
// driver ("lcd" device, LCDC + hardware TCON). See bobo_backend/display.h for what is offered.
//
// One refresh:
//   1. changed area: the caller's dirty rectangles, or (dirty == nullptr) a row diff of the frame
//      against the copy of what was last submitted - word compares in PSRAM, ~1-2 ms for the 1-bit
//      frame - grouped into at most 16 boxes;
//   2. each box is one driver chunk of a single request (M2): the driver copies only those pixels
//      into its scan buffer (1-bit rows straight, A4 through the M2 tile transpose) and itself
//      tracks which 64 B blocks changed;
//   3. waveform: Full/Half/Init -> GC16; Text -> DU; Fast -> DU on the 1-bit frame (its content is
//      black/white, so DU loses nothing) or GL16_FAST on the grey frame; Partial -> GL16_FAST;
//      Auto -> the platform policy;
//   4. wait = true returns when the last frame has been scanned; the TPS65185 power-down (~160 ms)
//      finishes in the driver's own thread.
// prepare() powers the panel up from the caller's thread so the ~50 ms supply start overlaps the
// rendering that follows; tick() drops it again when no submit came within 1 s.
#include <rtdevice.h>
#include <rtthread.h>

#include <algorithm>
#include <cstring>

#include "bobo/display.h"
#include "bobo/log.h"
#include "bobo/mem.h"
#include "bobo/os.h"
#include "sifli_hal.h"

extern "C" {
#include "epd_panel_stats.h"
#include "epd_waveform.h"
// Defined unconditionally in the driver (reference57/epd_e0470a03.c); the header declares it only
// with the SDK option LCD_FB_USING_NONE, which bobo-sifli does not select.
void epd_display_queue_chunk(const void* pixels, uint32_t stride, bool first, bool last);
// bobo-sifli SF-M6 (reference57/epd_e0470a03.c): native-orientation 4 bpp rows, no transpose.
void epd_display_queue_chunk_gray4n(const void* pixels, uint32_t stride, bool first, bool last);
}

namespace bobo::display::sifli {
namespace {

constexpr const char* kTag = "panel";
constexpr int kMaxBoxes = 16;
constexpr int kPW = LCD_HOR_RES_MAX;  // portrait width (684)
constexpr int kPH = LCD_VER_RES_MAX;  // portrait height (1216)
constexpr int kMW = kPH, kMH = kPW;  // native frames are landscape (panel layout): 1216 x 684
constexpr int kMStride = kMW / 8;
// SF-M6: Gray4 in the panel's native orientation too (feature/port 06c52b11), 608 B/row: no transpose.
constexpr int kGW = kMW, kGH = kMH;
constexpr int kG4Stride = kGW / 2;
constexpr int kRowGap = 16;             // changed rows closer than this share a box
constexpr uint32_t kVisibleTimeoutMs = 6000;
static_assert(kMW % 32 == 0, "1-bit rows are compared in 32-pixel words");
static_assert(kG4Stride == 608 && kG4Stride % 4 == 0, "E0470A03 native 4 bpp rows (whole words)");

struct Box {
  int x0, y0, x1, y1;  // inclusive, in the frame's own coordinates
};

SubmitPolicy g_policy = SubmitPolicy::DirtyRects;
rt_device_t g_lcd = nullptr;
uint8_t* g_g4 = nullptr;
uint8_t* g_g4Shadow = nullptr;
uint8_t* g_m1 = nullptr;
uint8_t* g_m1Shadow = nullptr;
Format g_active = Format::Gray4;
Format g_shown = Format::Gray4;  // format of the last submit
bool g_fresh = true;              // nothing shown since begin(): the first refresh is a Full one
bool g_whole = false;             // format switch: the next submit takes the whole frame
bool g_monoDu = true;
bool g_inflight = false;
uint32_t g_inflightSeq = 0;
bool g_prepared = false;
uint32_t g_preparedAt = 0;
RefreshStats g_stats;
uint32_t g_completedBefore = 0;
Timeline g_tl;
Box g_settle{};
bool g_settlePending = false;
bool g_duBinary = false;  // SF-M7: the next DU on the grey frame changes only black/white pixels (no settle)
int g_lastDriverMode = -1;
uint32_t g_g4Lends = 0;  // SF-DISP: frame(Gray4) hand-outs (a fused writer checks nobody else took the frame since)
bool g_g4ShadowStale = false;  // SF-DISP: a synced (fused) submit left the Gray4 shadow behind: next own diff = whole

const char* driverModeName(int mode) {
  switch (mode) {
    case -1:
      return "NONE";
    case 0:
      return "GC";
    case 1:
      return "INPUT_DU";
    case 3:
      return "INIT";
    case 4:
      return "GL_FAST";
    case 5:
      return "GL";
    case 16:
      return "TEXT";
    default:
      return "OTHER";
  }
}

Waveform waveformOf(int driverMode) {
  switch (driverMode) {
    case 0:
      return Waveform::Full;
    case 1:
      return Waveform::Text;
    case 3:
      return Waveform::Init;
    case 5:
      return Waveform::Partial;
    default:
      return Waveform::Fast;
  }
}

void push(Box* out, int& n, const Box& b) {
  if (n < kMaxBoxes) {
    out[n++] = b;
    return;
  }
  Box& u = out[n - 1];
  u.x0 = std::min(u.x0, b.x0);
  u.y0 = std::min(u.y0, b.y0);
  u.x1 = std::max(u.x1, b.x1);
  u.y1 = std::max(u.y1, b.y1);
}

// Rows of `cur` that differ from `shadow`, as boxes; the changed words are copied into `shadow`.
// words: 32-bit words compared per row; pxPerWord: pixels per word; tail: extra bytes after them.
int diffRows(const uint8_t* cur, uint8_t* shadow, int rows, int stride, int words, int pxPerWord, int tailBytes,
             int pxPerByte, int width, Box* out) {
  int n = 0;
  bool open = false;
  Box box{};
  int lastRow = -1000;
  for (int r = 0; r < rows; ++r) {
    const uint8_t* a8 = cur + r * stride;
    uint8_t* b8 = shadow + r * stride;  // Gray4 rows (342 B) are only 2-byte aligned: memcpy loads
    int first = -1, last = -1;
    for (int w = 0; w < words; ++w) {
      uint32_t av, bv;
      memcpy(&av, a8 + 4 * w, 4);
      memcpy(&bv, b8 + 4 * w, 4);
      if (av != bv) {
        if (first < 0) first = w;
        last = w;
      }
    }
    int c0 = first < 0 ? width : first * pxPerWord;
    int c1 = last < 0 ? -1 : last * pxPerWord + pxPerWord - 1;
    if (first >= 0) memcpy(b8 + 4 * first, a8 + 4 * first, static_cast<size_t>(last - first + 1) * 4u);
    for (int t = 0; t < tailBytes; ++t) {
      const int i = words * 4 + t;
      if (a8[i] != b8[i]) {
        b8[i] = a8[i];
        c0 = std::min(c0, i * pxPerByte);
        c1 = std::max(c1, std::min(width - 1, i * pxPerByte + pxPerByte - 1));
      }
    }
    if (c1 < 0) continue;
    if (open && r - lastRow <= kRowGap) {
      box.x0 = std::min(box.x0, c0);
      box.x1 = std::max(box.x1, c1);
      box.y1 = r;
    } else {
      if (open) push(out, n, box);
      box = Box{c0, r, c1, r};
      open = true;
    }
    lastRow = r;
  }
  if (open) push(out, n, box);
  return n;
}

// Caller rectangles -> boxes in frame coordinates, clamped; 1-bit boxes widened to whole bytes, 4 bpp boxes to whole
// 4-pixel words (the driver stores scan-buffer words).
int fromRects(const Rect* in, size_t count, bool mono, Box* out) {
  const int w = mono ? kMW : kGW, h = mono ? kMH : kGH;
  int n = 0;
  for (size_t i = 0; i < count; ++i) {
    Box b{in[i].x, in[i].y, in[i].x + in[i].w - 1, in[i].y + in[i].h - 1};
    b.x0 = std::max(b.x0, 0);
    b.y0 = std::max(b.y0, 0);
    b.x1 = std::min(b.x1, w - 1);
    b.y1 = std::min(b.y1, h - 1);
    if (b.x0 > b.x1 || b.y0 > b.y1) continue;
    if (mono) {
      b.x0 &= ~7;
      b.x1 |= 7;
    } else {
      b.x0 &= ~3;
      b.x1 |= 3;
    }
    push(out, n, b);
  }
  return n;
}

void syncShadow(const Box* boxes, int n, bool mono) {
  for (int i = 0; i < n; ++i) {
    const Box& b = boxes[i];
    if (mono) {
      for (int r = b.y0; r <= b.y1; ++r)
        memcpy(g_m1Shadow + r * kMStride + b.x0 / 8, g_m1 + r * kMStride + b.x0 / 8,
               static_cast<size_t>((b.x1 - b.x0 + 1) / 8));
    } else {
      for (int r = b.y0; r <= b.y1; ++r)
        memcpy(g_g4Shadow + r * kG4Stride + b.x0 / 2, g_g4 + r * kG4Stride + b.x0 / 2,
               static_cast<size_t>((b.x1 - b.x0 + 1) / 2));
    }
  }
}

void finishInflight() {
  if (!g_inflight) return;
  epd_panel_wait_visible(g_inflightSeq, kVisibleTimeoutMs);
  g_inflight = false;
}

// Hands the boxes to the driver as one request with draw mode `dm`. src: the full frame to take the pixels from
// (nullptr = the working frame g_m1 / g_g4; SF-INPUT's overlay passes its own).
bool run(const Box* boxes, int n, bool mono, int dm, Waveform used, bool wait, const uint8_t* src = nullptr) {
  const bool wasPrepared = g_prepared;
  epd_panel_stats_snapshot_t before;
  epd_panel_stats_snapshot(&before);
  g_completedBefore = before.completed;
  if (dm == EPD_DRAW_MODE_FULL) epd_wave_request_full();
  epd_wave_submit_frame(static_cast<EpdDrawMode>(dm));
  const uint32_t seq0 = epd_panel_visible_seq();
  const auto* ops = rt_graphix_ops(g_lcd);
  uint32_t pixels = 0;
  bobo_epd_a4_legacy = false;  // SF-M6: no portrait A4 path any more (legacy policy = full frame)
  for (int i = 0; i < n; ++i) {
    const Box& b = boxes[i];
    const bool first = i == 0, last = i + 1 == n;
    int x0, y0, x1, y1;  // the driver's portrait area
    const char* p;
    if (mono) {
      x0 = kPW - 1 - b.y1;
      x1 = kPW - 1 - b.y0;
      y0 = b.x0;
      y1 = b.x1;
      const uint8_t* m1 = src ? src : g_m1;
      p = reinterpret_cast<const char*>(m1);
      epd_display_queue_chunk_mono1(m1, kMStride, first, last);
    } else {
      // SF-M6: native 4 bpp, same area mapping as the 1-bit frame (no transpose in the driver).
      x0 = kPW - 1 - b.y1;
      x1 = kPW - 1 - b.y0;
      y0 = b.x0;
      y1 = b.x1;
      const uint8_t* g4 = src ? src : g_g4;
      p = reinterpret_cast<const char*>(g4);
      epd_display_queue_chunk_gray4n(g4, static_cast<uint32_t>(kG4Stride), first, last);
    }
    ops->set_window(x0, y0, x1, y1);
    if (last)
      ops->draw_rect_async(p, x0, y0, x1, y1);
    else
      ops->draw_rect(p, x0, y0, x1, y1);
    pixels += static_cast<uint32_t>((b.x1 - b.x0 + 1) * (b.y1 - b.y0 + 1));
  }
  g_tl.queued = rt_tick_get();
  g_tl.pixels = pixels;
  g_tl.boxes = static_cast<uint16_t>(n);
  g_tl.drawMode = dm == EPD_DRAW_MODE_FULL      ? "FULL(GC16)"
                  : dm == EPD_DRAW_MODE_INPUT   ? "INPUT(DU)"
                  : dm == EPD_DRAW_MODE_PARTIAL ? "PARTIAL(GL16_FAST)"
                                                : "AUTO";
  g_prepared = false;
  bool ok = true;
  if (wait) {
    ok = epd_panel_wait_visible(seq0, kVisibleTimeoutMs) == RT_EOK;
    bobo_epd_a4_legacy = false;
  } else {
    g_inflight = true;
    g_inflightSeq = seq0;
  }
  epd_panel_bobo_times_t t;
  epd_panel_bobo_times(&t);
  g_tl.earlyPower = wasPrepared ? t.early_power : 0;
  g_tl.powerOnStart = t.poweron_start;
  g_tl.powerOnDone = t.poweron_done;
  g_tl.scanStart = wait ? t.scan_start : 0;
  g_tl.lastChunk = wait ? t.last_chunk : 0;
  g_tl.copied = wait ? t.copied : 0;
  g_tl.prepared = wait ? t.prepared : 0;
  g_tl.visible = wait && ok ? t.visible : 0;
  g_tl.returned = rt_tick_get();
  RefreshStats r;
  r.mode = used;
  r.pixels = pixels;
  r.submitMs = g_tl.returned - g_tl.submitStart;
  r.diffMs = g_tl.diffUs / 1000u;
  r.visibleMs = g_tl.visible ? g_tl.visible - g_tl.submitStart : kNotMeasured;
  g_stats = r;
  return ok;
}

}  // namespace

// ARC-MENU: the refresh in flight only - HalDisplay::waitRefreshComplete()'s contract (the frame may be written
// again once that refresh is on the glass). waitIdle() also waits for the rails' power-down (up to 4 s): for sleep.
void waitScanned() { finishInflight(); }

bool begin(bool seamless) {
  if (g_lcd) return true;
  rt_device_t lcd = rt_device_find("lcd");
  if (!lcd || rt_device_open(lcd, RT_DEVICE_OFLAG_RDWR) != RT_EOK) {
    BOBO_LOGE(kTag, "lcd device missing or busy");
    return false;
  }
  uint16_t format = RTGRAPHIC_PIXEL_FORMAT_GRAY4;
  if (rt_device_control(lcd, RTGRAPHIC_CTRL_SET_BUF_FORMAT, &format) != RT_EOK) {
    BOBO_LOGE(kTag, "GRAY4 rejected");
    rt_device_close(lcd);
    return false;
  }
  const size_t g4 = static_cast<size_t>(kG4Stride) * kGH, m1 = static_cast<size_t>(kMStride) * kMH;
  g_g4 = static_cast<uint8_t*>(mem::alloc(g4, mem::Psram));
  g_g4Shadow = static_cast<uint8_t*>(mem::alloc(g4, mem::Psram));
  g_m1 = static_cast<uint8_t*>(mem::alloc(m1, mem::Psram));
  g_m1Shadow = static_cast<uint8_t*>(mem::alloc(m1, mem::Psram));
  if (!g_g4 || !g_g4Shadow || !g_m1 || !g_m1Shadow) {
    BOBO_LOGE(kTag, "no PSRAM for the frames");
    rt_device_close(lcd);
    return false;
  }
  memset(g_g4, 0xff, g4);
  memset(g_g4Shadow, 0xff, g4);
  memset(g_m1, 0xff, m1);
  memset(g_m1Shadow, 0xff, m1);
  g_fresh = !seamless;
  g_lcd = lcd;
  return true;
}

Caps caps() {
  Caps c;
  c.width = static_cast<uint16_t>(kMW);  // the panel's native size (06c52b11); FrameInfo per frame
  c.height = static_cast<uint16_t>(kMH);
  c.grayLevels = 16;
  c.formats = static_cast<uint8_t>(formatBit(Format::Gray4) | formatBit(Format::Mono1));
  c.grayPlanes = false;
  c.partialRegions = true;
  c.asyncRefresh = true;
  c.prepareOverlap = true;
  return c;
}

FrameInfo frame(Format format) {
  FrameInfo f;
  if (!g_lcd) return f;
  if (format == Format::Gray4) {
    f = FrameInfo{g_g4, static_cast<uint16_t>(kGW), static_cast<uint16_t>(kGH), static_cast<uint32_t>(kG4Stride),
                  Format::Gray4, true};
    ++g_g4Lends;
  } else if (format == Format::Mono1) {
    f = FrameInfo{g_m1, static_cast<uint16_t>(kMW), static_cast<uint16_t>(kMH), static_cast<uint32_t>(kMStride),
                  Format::Mono1, true};
  } else {
    return f;
  }
  if (format != g_active) finishInflight();
  g_active = format;
  if (format != g_shown) g_whole = true;
  return f;
}

bool prepare(Waveform) {
  if (!g_lcd) return false;
  finishInflight();
  const int r = epd_panel_power_prepare();
  if (r == 1 && epd_panel_early_powered()) {
    g_prepared = true;
    g_preparedAt = rt_tick_get();
  }
  return r == 1;
}

namespace {
bool submitImpl(Waveform mode, const Rect* dirty, size_t count, bool wait, bool synced);
}  // namespace

bool submit(Waveform mode, const Rect* dirty, size_t count, bool wait, bool /*powerOffAfter: always*/) {
  return submitImpl(mode, dirty, count, wait, false);
}

bool submitSynced(Waveform mode, const Rect* boxes, size_t count, bool wait) {
  return submitImpl(mode, boxes, count, wait, true);
}

uint8_t* gray4Shadow() { return g_g4Shadow; }
uint32_t gray4Lends() { return g_g4Lends; }
void markGray4ShadowStale() { g_g4ShadowStale = true; }
void forceWholeNext() { g_whole = true; }

namespace {
// synced (SF-DISP): `dirty` are the exact changed boxes and the caller already wrote them into the diff shadow.
bool submitImpl(Waveform mode, const Rect* dirty, size_t count, bool wait, bool synced) {
  if (!g_lcd) return false;
  // ANIM: an animation owns the panel (epd_panel_anim_begin .. end); its caller repaints afterwards. A request now
  // would hit the driver's !drawing assert.
  if (epd_panel_anim_active()) return false;
  finishInflight();
  g_tl = Timeline{};
  g_tl.submitStart = rt_tick_get();
  const bool mono = g_active == Format::Mono1;
  const uint64_t d0 = os::now_us();
  Box boxes[kMaxBoxes];
  int n = 0;
  // SF-DISP: a Gray4 row diff against a shadow that fused submits left behind would miss changes: whole frame.
  const bool whole = g_fresh || g_whole || g_policy != SubmitPolicy::DirtyRects || (!mono && !synced && g_g4ShadowStale);
  if (whole) {
    boxes[0] = mono ? Box{0, 0, kMW - 1, kMH - 1} : Box{0, 0, kGW - 1, kGH - 1};
    n = 1;
    if (mono) {
      memcpy(g_m1Shadow, g_m1, static_cast<size_t>(kMStride) * kMH);
    } else {
      memcpy(g_g4Shadow, g_g4, static_cast<size_t>(kG4Stride) * kGH);
      g_g4ShadowStale = false;
    }
  } else if (dirty && count) {
    n = fromRects(dirty, count, mono, boxes);
    if (!synced) syncShadow(boxes, n, mono);
  } else if (synced) {
    n = 0;  // the caller found no change
  } else if (mono) {
    n = diffRows(g_m1, g_m1Shadow, kMH, kMStride, kMStride / 4, 32, 0, 8, kMW, boxes);
  } else {
    n = diffRows(g_g4, g_g4Shadow, kGH, kG4Stride, kG4Stride / 4, 8, 0, 2, kGW, boxes);
  }
  g_tl.diffUs = static_cast<uint32_t>(os::now_us() - d0);
  g_tl.diffDone = rt_tick_get();
  g_shown = g_active;
  g_whole = false;
  if (!n) {  // nothing changed on screen
    g_stats = RefreshStats{};
    g_stats.mode = mode;
    g_tl.returned = rt_tick_get();
    g_tl.drawMode = "UNCHANGED";
    return true;
  }
  int dm;
  Waveform used;
  if (g_fresh || mode == Waveform::Full || mode == Waveform::Half || mode == Waveform::Init) {
    dm = EPD_DRAW_MODE_FULL;
    used = mode == Waveform::Init ? Waveform::Init : Waveform::Full;
  } else if (mode == Waveform::Text || mode == Waveform::Ui || (mode == Waveform::Fast && mono && g_monoDu)) {
    dm = EPD_DRAW_MODE_INPUT;
    used = Waveform::Text;
  } else if (mode == Waveform::Auto) {
    dm = EPD_DRAW_MODE_AUTO;
    used = Waveform::Auto;
  } else {
    dm = EPD_DRAW_MODE_PARTIAL;
    used = mode == Waveform::Partial ? Waveform::Partial : Waveform::Fast;
  }
  g_fresh = false;
  // U-08: a whole-frame GC16 (of either frame) repainted every pixel: a pending GL16_FAST settle of the Gray4 frame
  // would only put an older grey picture back.
  if (dm == EPD_DRAW_MODE_FULL && whole) g_settlePending = false;
  const bool duBinary = g_duBinary;
  g_duBinary = false;
  // DU on grey content quantizes the new edges: remember the area for one GL16_FAST pass (settle()).
  // Not when the caller says the changed pixels are black/white (1-bit content over a grey page, SF-M7).
  if (dm == EPD_DRAW_MODE_INPUT && !mono && duBinary) {
    // nothing to settle
  } else if (dm == EPD_DRAW_MODE_INPUT && !mono) {
    for (int i = 0; i < n; ++i) {
      if (!g_settlePending) {
        g_settle = boxes[i];
        g_settlePending = true;
      } else {
        g_settle.x0 = std::min(g_settle.x0, boxes[i].x0);
        g_settle.y0 = std::min(g_settle.y0, boxes[i].y0);
        g_settle.x1 = std::max(g_settle.x1, boxes[i].x1);
        g_settle.y1 = std::max(g_settle.y1, boxes[i].y1);
      }
    }
  } else if (!mono && dm != EPD_DRAW_MODE_INPUT && g_settlePending && n == 1 && boxes[0].x0 == 0 &&
             boxes[0].y0 == 0 && boxes[0].x1 == kGW - 1 && boxes[0].y1 == kGH - 1) {
    g_settlePending = false;  // a grey refresh of the whole frame settles everything
  }
  return run(boxes, n, mono, dm, used, wait);
}
}  // namespace

void waitIdle() {
  finishInflight();
  for (int i = 0; i < 4000 && !epd_panel_idle(); ++i) {
    epd_panel_power_off_now();  // SF-DISP: a power hold ends now instead of running out (no-op otherwise)
    rt_thread_mdelay(1);
  }
}

void sleep() {
  waitIdle();
  if (epd_panel_early_powered()) epd_panel_power_release_early();
  g_prepared = false;
}

RefreshStats lastStats() {
  RefreshStats r = g_stats;
  epd_panel_stats_snapshot_t s;
  epd_panel_stats_snapshot(&s);
  r.seq = s.completed;
  r.errors = s.errors;
  if (s.completed != g_completedBefore) {
    g_lastDriverMode = s.last_mode;
    r.mode = waveformOf(s.last_mode);
    r.frames = static_cast<uint16_t>(s.frame_count);
    r.prepareMs = s.prepare_ms;
    r.powerOnMs = s.poweron_ms;
    r.scanMs = s.scan_ms;
    r.framePeriodUs = s.frame_count ? s.scan_ms * 1000u / s.frame_count : kNotMeasured;
    r.powerOffMs = s.poweroff_ms;
    r.totalMs = s.elapsed_ms;
  }
  return r;
}

Timeline lastTimeline() { return g_tl; }

const char* lastDriverMode() {
  epd_panel_stats_snapshot_t s;
  epd_panel_stats_snapshot(&s);
  return driverModeName(s.completed != g_completedBefore ? s.last_mode : g_lastDriverMode);
}

void tick(uint32_t nowMs) {
  if (g_prepared && !g_inflight && nowMs - g_preparedAt > 1000u) {
    epd_panel_power_release_early();
    g_prepared = false;
  }
}

bool settlePending() { return g_settlePending; }

bool settle() {
  if (!g_lcd || !g_settlePending) return false;
  finishInflight();
  g_settlePending = false;
  g_tl = Timeline{};
  g_tl.submitStart = rt_tick_get();
  g_tl.diffDone = g_tl.submitStart;
  const Box b = g_settle;
  return run(&b, 1, false, EPD_DRAW_MODE_PARTIAL, Waveform::Partial, true);
}

void setMonoFastDu(bool du) { g_monoDu = du; }
void markBinaryDu() { g_duBinary = true; }

FrameInfo peek(Format format) {
  if (!g_lcd) return FrameInfo{};
  if (format == Format::Mono1)
    return FrameInfo{g_m1, static_cast<uint16_t>(kMW), static_cast<uint16_t>(kMH), static_cast<uint32_t>(kMStride),
                     Format::Mono1, true};
  return FrameInfo{g_g4, static_cast<uint16_t>(kGW), static_cast<uint16_t>(kGH), static_cast<uint32_t>(kG4Stride),
                   Format::Gray4, true};
}

Format shownFormat() { return g_shown; }
const uint8_t* shownMono1() { return g_m1Shadow; }

bool idle() {
  if (g_inflight) {
    if (epd_panel_visible_seq() == g_inflightSeq) return false;
    g_inflight = false;
  }
  return epd_panel_idle() || (epd_panel_early_powered() && g_prepared);
}

void setSubmitPolicy(SubmitPolicy p) { g_policy = p; }
SubmitPolicy submitPolicy() { return g_policy; }
const char* policyName(SubmitPolicy p) {
  switch (p) {
    case SubmitPolicy::FullFrame:
      return "full-frame";
    case SubmitPolicy::FullFrameLegacy:
      return "full-frame-legacy";
    default:
      return "dirty-rects";
  }
}

}  // namespace bobo::display::sifli

// ---- SF-INPUT (U13): the edge-gesture hint overlay (hal/sifli/display_overlay.h) ----------------------------------
#include "display_overlay.h"

namespace bobo::display::sifli {
namespace {
uint8_t* g_ovM1 = nullptr;  // full-size private 1-bit frame (PSRAM, allocated on first use): the shadow + the hint
// 2.5.5: the Gray4 hint is a ROW BAND, not a whole frame. A whole Gray4 frame is 415,872 B, more than PSRAM's largest
// free block after a few hours (369,152 B in the v1940 soak: psram_fail +8 per cycle, the hint never drawn over a grey
// page). The driver reads only the box's rows (gray4n_store_*: pixels + row * stride + x0 / 2 for rows y0..y1), so the
// band holds rows y0..y1 at the frame's stride and the driver is given a base that maps row y0 onto the band.
uint8_t* g_ovG4 = nullptr;
size_t g_ovG4Cap = 0;  // bytes held by g_ovG4 (grows to the tallest box shown; ~20 KB for the 60-row hint)
uint32_t g_ovG4Fails = 0;
bool g_ovVisible = false;
bool g_ovGrey = false;
Box g_ovBox{};
OverlayStats g_ovStats;

// A driver request that leaves BoBo's latency / stats records as they were (the overlay is not one of its frames).
bool runQuiet(const Box& b, bool mono, int dm, Waveform used, const uint8_t* src) {
  const Timeline tl = g_tl;
  const RefreshStats st = g_stats;
  const uint32_t before = g_completedBefore;
  const bool ok = run(&b, 1, mono, dm, used, false, src);
  g_tl = tl;
  g_stats = st;
  g_completedBefore = before;
  return ok;
}
}  // namespace

bool overlayShow(int x, int y, int w, int h, const uint8_t* ink, const uint8_t* mask) {
  if (!g_lcd || w <= 0 || h <= 0) return false;
  if (g_ovVisible) overlayHide();
  finishInflight();
  const bool mono = g_shown == Format::Mono1;
  const int fw = mono ? kMW : kGW, fh = mono ? kMH : kGH;
  Box b{x, y, x + w - 1, y + h - 1};
  b.x0 = std::max(b.x0, 0);
  b.y0 = std::max(b.y0, 0);
  b.x1 = std::min(b.x1, fw - 1);
  b.y1 = std::min(b.y1, fh - 1);
  if (b.x0 > b.x1 || b.y0 > b.y1) return false;
  if (mono) {
    b.x0 &= ~7;
    b.x1 |= 7;
  } else {
    b.x0 &= ~3;
    b.x1 |= 3;
  }
  const size_t stride = mono ? kMStride : kG4Stride;
  uint8_t* buf = nullptr;  // where the box's rows are written: row r at buf + (r - rowBase) * stride
  int rowBase = 0;
  if (mono) {
    if (!g_ovM1) g_ovM1 = static_cast<uint8_t*>(mem::alloc(stride * static_cast<size_t>(fh), mem::Psram));
    if (!g_ovM1) return false;
    buf = g_ovM1;
  } else {
    const size_t need = stride * static_cast<size_t>(b.y1 - b.y0 + 1);
    if (g_ovG4Cap < need) {
      mem::free(g_ovG4);
      g_ovG4 = static_cast<uint8_t*>(mem::alloc(need, mem::Psram));
      g_ovG4Cap = g_ovG4 ? need : 0;
    }
    if (!g_ovG4) {
      ++g_ovG4Fails;
      return false;
    }
    buf = g_ovG4;
    rowBase = b.y0;
  }
  // What is on the glass: the diff shadow, or on a grey page after SF-DISP's fused submits (which leave the shadow
  // behind) the Gray4 frame itself - it holds exactly the last fused refresh while no render runs (render lock).
  const uint8_t* shadow = mono ? g_m1Shadow : (g_g4ShadowStale ? g_g4 : g_g4Shadow);
  for (int r = b.y0; r <= b.y1; ++r) {
    const size_t col = mono ? static_cast<size_t>(b.x0 / 8) : static_cast<size_t>(b.x0 / 2);
    memcpy(buf + static_cast<size_t>(r - rowBase) * stride + col, shadow + static_cast<size_t>(r) * stride + col,
           mono ? static_cast<size_t>((b.x1 - b.x0 + 1) / 8) : static_cast<size_t>((b.x1 - b.x0 + 1) / 2));
  }
  uint32_t px = 0;
  for (int j = 0; j < h; ++j) {
    const int r = y + j;
    if (r < b.y0 || r > b.y1) continue;
    for (int i = 0; i < w; ++i) {
      const int c = x + i;
      if (c < b.x0 || c > b.x1 || !mask[j * w + i]) continue;
      const bool black = ink[j * w + i] != 0;
      if (mono) {
        uint8_t& byte = buf[static_cast<size_t>(r) * stride + c / 8];
        const uint8_t bit = static_cast<uint8_t>(0x80 >> (c % 8));
        byte = black ? static_cast<uint8_t>(byte & ~bit) : static_cast<uint8_t>(byte | bit);
      } else {
        uint8_t& byte = buf[static_cast<size_t>(r - rowBase) * stride + c / 2];
        const int shift = (c & 1) ? 4 : 0;  // leftmost pixel in the low nibble
        byte = static_cast<uint8_t>((byte & ~(0x0F << shift)) | ((black ? 0x0 : 0xF) << shift));
      }
      ++px;
    }
  }
  g_ovBox = b;
  g_ovGrey = !mono;
  g_ovVisible = true;
  ++g_ovStats.shows;
  g_ovStats.lastPixels = px;
  g_ovStats.grey = !mono;
  // The frame-layout address the driver indexes with (row * stride): for the Gray4 band, row b.y0 lands on buf[0].
  // Only rows b.y0..b.y1 are ever read (the box), all inside the band; computed as an integer, never dereferenced.
  const auto* frame = reinterpret_cast<const uint8_t*>(reinterpret_cast<uintptr_t>(buf) -
                                                       static_cast<uintptr_t>(rowBase) * stride);
  return runQuiet(b, mono, EPD_DRAW_MODE_INPUT, Waveform::Text, frame);
}


bool overlayHide() {
  if (!g_ovVisible || !g_lcd) return false;
  finishInflight();
  g_ovVisible = false;
  ++g_ovStats.hides;
  // What BoBo last showed in the box is its shadow: DU puts a 1-bit page back exactly, a grey page needs GL16.
  return g_ovGrey ? runQuiet(g_ovBox, false, EPD_DRAW_MODE_PARTIAL, Waveform::Partial,
                             g_g4ShadowStale ? g_g4 : g_g4Shadow)
                  : runQuiet(g_ovBox, true, EPD_DRAW_MODE_INPUT, Waveform::Text, g_m1Shadow);
}

bool overlayVisible() { return g_ovVisible; }
OverlayStats overlayStats() {
  OverlayStats s = g_ovStats;
  s.greyBandBytes = static_cast<uint32_t>(g_ovG4Cap);
  s.greyAllocFails = g_ovG4Fails;
  return s;
}

}  // namespace bobo::display::sifli
