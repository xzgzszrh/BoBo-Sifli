// Host test for app/ghost_layers.h (U-09: the reader's overlays as a layer over its grey page).
//   g++ -std=c++17 -O2 -Wall -Wextra -I app tests/ghost_layers_test.cpp -o /tmp/ghost_layers_test && /tmp/ghost_layers_test
// A synthetic 16-level text page (glyph cores, dark and light anti-aliased edges, light hairlines) on the 4.7" native
// frame (1216 x 684), then toolbars / a panel / a dialog opened over it, updated, swapped and closed. Checks the
// picture the glass gets after every step (the Gray4 frame the refresh leaves), not the 1-bit page:
//   - while an overlay is up, none of the grey page shows in its area (every pixel there is the overlay's black/white);
//   - outside the overlay rectangles the grey page is untouched;
//   - after closing, the glass is the grey page again, pixel for pixel;
//   - the changed groups are all inside the boxes reported to the backend; the DU / GL16 flags are right;
//   - the U-08 merge (kept as bobo_disp layer 0) fails the first check on the same input (the test sees the bug).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

#include "ghost_layers.h"

using namespace bobo::ghost;

namespace {
constexpr int W = 1216, H = 684, RB = W / 8;
constexpr int kPad = 3;
uint32_t gExpand[256];
int gFailures = 0;

#define CHECK(cond, ...)                                  \
  do {                                                    \
    if (!(cond)) {                                        \
      ++gFailures;                                        \
      std::printf("FAIL %s:%d: ", __FILE__, __LINE__);    \
      std::printf(__VA_ARGS__);                           \
      std::printf("\n");                                  \
    }                                                     \
  } while (0)

void buildExpand() {
  for (int b = 0; b < 256; ++b) {
    uint32_t w = 0;
    for (int k = 0; k < 8; ++k)
      if (b & (0x80 >> k)) w |= 0xFu << (4 * k);
    gExpand[b] = w;
  }
}

struct Mono {
  std::vector<uint8_t> b = std::vector<uint8_t>(static_cast<size_t>(RB) * H, 0xFF);
  bool white(int x, int y) const { return b[static_cast<size_t>(y) * RB + x / 8] & (0x80 >> (x & 7)); }
  void set(int x, int y, bool isWhite) {
    uint8_t& v = b[static_cast<size_t>(y) * RB + x / 8];
    const uint8_t bit = static_cast<uint8_t>(0x80 >> (x & 7));
    v = isWhite ? static_cast<uint8_t>(v | bit) : static_cast<uint8_t>(v & ~bit);
  }
};

struct Gray {
  std::vector<uint32_t> w = std::vector<uint32_t>(static_cast<size_t>(RB) * H, 0xFFFFFFFFu);
  int get(int x, int y) const { return (w[static_cast<size_t>(y) * RB + x / 8] >> (4 * (x & 7))) & 15; }
  void set(int x, int y, int v) {
    uint32_t& word = w[static_cast<size_t>(y) * RB + x / 8];
    const int s = 4 * (x & 7);
    word = (word & ~(0xFu << s)) | (static_cast<uint32_t>(v & 15) << s);
  }
};

// The grey page: ink 0..15 per pixel -> Gray4 = 15 - ink, 1-bit page = ink >= 5 (GfxRenderer's bwMinInk).
struct Page {
  std::vector<uint8_t> ink = std::vector<uint8_t>(static_cast<size_t>(W) * H, 0);
  Gray g4;
  Mono m1;
  void inkAt(int x, int y, int v) {
    if (x < 0 || y < 0 || x >= W || y >= H) return;
    uint8_t& c = ink[static_cast<size_t>(y) * W + x];
    if (v > c) c = static_cast<uint8_t>(v);
  }
  void finish() {
    for (int y = 0; y < H; ++y)
      for (int x = 0; x < W; ++x) {
        const int v = ink[static_cast<size_t>(y) * W + x];
        g4.set(x, y, 15 - v);
        m1.set(x, y, v < 5);
      }
  }
};

// Text lines along native x (portrait y): glyph = a core block (ink 15), a dark edge ring (ink 9: black in the 1-bit
// page, grey on the glass), a light edge ring (ink 3: white in the 1-bit page, grey on the glass); plus isolated light
// hairlines (ink 4, no core anywhere near: the case pixel dilation would miss).
Page makePage() {
  Page p;
  std::mt19937 rng(1234);
  for (int lineX = 40; lineX + 30 < W - 40; lineX += 44) {    // a text line every 44 px of portrait height
    for (int y = 30; y + 24 < H - 30; y += 26) {             // glyph every 26 px across the portrait width
      if (rng() % 9 == 0) continue;                          // word gaps
      const int cw = 10 + static_cast<int>(rng() % 12), ch = 6 + static_cast<int>(rng() % 14);
      const int x0 = lineX + static_cast<int>(rng() % 6), y0 = y + static_cast<int>(rng() % 4);
      for (int yy = y0 - 2; yy < y0 + ch + 2; ++yy)
        for (int xx = x0 - 2; xx < x0 + cw + 2; ++xx) {
          const bool core = xx >= x0 && xx < x0 + cw && yy >= y0 && yy < y0 + ch;
          const bool ring1 = xx >= x0 - 1 && xx < x0 + cw + 1 && yy >= y0 - 1 && yy < y0 + ch + 1;
          p.inkAt(xx, yy, core ? 15 : ring1 ? 9 : 3);
        }
    }
    if (rng() % 3 == 0) {  // a hairline between this line and the next
      const int hx = lineX + 36, hy = 40 + static_cast<int>(rng() % 400);
      for (int yy = hy; yy < hy + 60; ++yy) p.inkAt(hx, yy, 4);
    }
  }
  p.finish();
  return p;
}

struct Box {
  int row, a, b;
};
struct Sink {
  std::vector<Box> rows;
  void addRow(int r, int a, int b) { rows.push_back({r, a, b}); }
};

struct Overlay {
  const char* name;
  int x0, y0, x1, y1;  // the overlay's own area (native, inclusive)
  bool dark;           // black fill (R2 band) or white (sheet, dialog)
};

// m1 = the 1-bit page with the overlay painted over it: its fill, a border for dialogs, and a few contrasting "glyphs"
// (text / icons) inside.
Mono paint(const Mono& page, const std::vector<Overlay>& overlays, int variant) {
  Mono m = page;
  for (const Overlay& o : overlays) {
    for (int y = o.y0; y <= o.y1; ++y)
      for (int x = o.x0; x <= o.x1; ++x) m.set(x, y, !o.dark);
    for (int k = 0; k < 6; ++k) {
      const int gx = o.x0 + 8 + ((k * 37 + variant * 11) % std::max(1, o.x1 - o.x0 - 30));
      const int gy = o.y0 + 8 + ((k * 53 + variant * 17) % std::max(1, o.y1 - o.y0 - 30));
      for (int y = gy; y < gy + 14 && y < o.y1; ++y)
        for (int x = gx; x < gx + 12 && x < o.x1; ++x) m.set(x, y, o.dark);
    }
  }
  return m;
}

bool inside(const Overlay& o, int x, int y) { return x >= o.x0 && x <= o.x1 && y >= o.y0 && y <= o.y1; }
bool inRects(const Rect* r, int n, int x, int y) {
  for (int i = 0; i < n; ++i)
    if (x >= r[i].x0 && x <= r[i].x1 && y >= r[i].y0 && y <= r[i].y1) return true;
  return false;
}

// The U-08 merge (hal_display_sifli.cpp mergeOverGrey, bobo_disp layer 0).
void legacyMerge(const Mono& m1, const Page& page, Gray& g4) {
  for (size_t i = 0; i < g4.w.size(); ++i) {
    const uint8_t d = static_cast<uint8_t>(m1.b[i] ^ page.m1.b[i]);
    uint32_t w = page.g4.w[i];
    if (d) w = (w & ~gExpand[d]) | (gExpand[m1.b[i]] & gExpand[d]);
    g4.w[i] = w;
  }
}

struct Glass {
  Gray g4;          // what the glass shows (the backend's Gray4 frame)
  Rect rects[kMaxRects];
  int n = 0;        // the overlay rectangles on it
  std::vector<uint8_t> work = std::vector<uint8_t>(workBytes(H, RB));
};

struct Step {
  ComposeStats st;
  int n = 0;
  Scan scan;
};

// One refresh of the 1-bit frame m1 over the grey page (what showOverGrey does), fused (g4 is the glass) or not.
Step refresh(Glass& gl, const Page& page, const Mono& m1, bool fused) {
  Step s;
  s.scan = scanChanges(m1.b.data(), page.m1.b.data(), H, RB, gl.work.data());
  Rect cur[kMaxRects];
  s.n = overlayRects(H, RB, kPad, gl.work.data(), cur, kMaxRects);
  const Gray before = gl.g4;
  Sink sink;
  composeLayers(m1.b.data(), page.g4.w.data(), cur, s.n, gl.rects, gl.n, !fused, gl.g4.w.data(), H, RB, gExpand,
                sink, s.st);
  // Every word that changed lies inside a reported row span.
  std::vector<int> lo(H, RB), hi(H, -1);
  for (const Box& b : sink.rows) {
    lo[b.row] = b.a;
    hi[b.row] = b.b;
  }
  int outside = 0;
  for (int y = 0; y < H; ++y)
    for (int c = 0; c < RB; ++c) {
      const size_t i = static_cast<size_t>(y) * RB + c;
      if (before.w[i] != gl.g4.w[i] && (c < lo[y] || c > hi[y])) ++outside;
    }
  CHECK(fused == false || outside == 0, "%d changed words outside the reported boxes", outside);
  memcpy(gl.rects, cur, sizeof(cur));
  gl.n = s.n;
  return s;
}

// While `overlays` are up: their area shows only the 1-bit frame; outside the rectangles the grey page is untouched.
void checkUp(const char* what, const Glass& gl, const Page& page, const Mono& m1, const std::vector<Overlay>& overlays) {
  long greyInOverlay = 0, wrongInOverlay = 0, pageChangedOutside = 0, spill = 0, notPage = 0;
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x) {
      const int v = gl.g4.get(x, y);
      bool in = false;
      for (const Overlay& o : overlays) in = in || inside(o, x, y);
      if (in) {
        if (v != 0 && v != 15) ++greyInOverlay;
        if (v != (m1.white(x, y) ? 15 : 0)) ++wrongInOverlay;
      } else if (!inRects(gl.rects, gl.n, x, y)) {
        if (v != page.g4.get(x, y)) ++pageChangedOutside;
      } else {
        ++spill;  // page pixels inside a rectangle but outside the overlay: shown black/white while it is up
        if (v != page.g4.get(x, y)) ++notPage;
      }
    }
  std::printf("%-34s rects=%d grey_in_overlay=%ld wrong_in_overlay=%ld page_changed_outside=%ld spill_px=%ld "
              "(of which off-page %ld)\n",
              what, gl.n, greyInOverlay, wrongInOverlay, pageChangedOutside, spill, notPage);
  CHECK(greyInOverlay == 0, "%s: %ld grey pixels of the page show through the overlay", what, greyInOverlay);
  CHECK(wrongInOverlay == 0, "%s: %ld overlay pixels differ from the 1-bit frame", what, wrongInOverlay);
  CHECK(pageChangedOutside == 0, "%s: %ld page pixels outside the overlay rectangles changed", what,
        pageChangedOutside);
}

void checkPage(const char* what, const Glass& gl, const Page& page) {
  long diff = 0;
  for (size_t i = 0; i < gl.g4.w.size(); ++i) diff += gl.g4.w[i] != page.g4.w[i];
  std::printf("%-34s rects=%d words_off_page=%ld\n", what, gl.n, diff);
  CHECK(diff == 0, "%s: the glass is not the grey page again (%ld words differ)", what, diff);
  CHECK(gl.n == 0, "%s: %d overlay rectangles left", what, gl.n);
}

void scenario(const char* name, const Page& page, const std::vector<Overlay>& ov, bool fused) {
  std::printf("--- %s (%s)\n", name, fused ? "fused" : "full pass");
  Glass gl;
  gl.g4 = page.g4;  // the grey page was just shown (ink4)
  if (!fused) {     // someone else took the Gray4 frame: its content says nothing about the glass
    for (auto& w : gl.g4.w) w ^= 0x00F0F000u;
  }
  const Mono open = paint(page.m1, ov, 0);
  Step s = refresh(gl, page, open, fused);
  checkUp("open", gl, page, open, ov);
  if (fused) {
    CHECK(s.st.greySource, "open over grey text: greySource must be set (GL16, not DU)");
    CHECK(s.st.restoredGroups == 0, "open: nothing of the page comes back");
  }
  // The U-08 merge on the same input shows the page through the overlay.
  Gray legacy = page.g4;
  legacyMerge(open, page, legacy);
  long legacyGrey = 0;
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x) {
      bool in = false;
      for (const Overlay& o : ov) in = in || inside(o, x, y);
      const int v = legacy.get(x, y);
      if (in && v != 0 && v != 15) ++legacyGrey;
    }
  std::printf("%-34s grey_in_overlay=%ld (the U-08 merge: the bug)\n", "legacy merge, same frame", legacyGrey);
  CHECK(legacyGrey > 0, "the synthetic page should expose the old merge");

  // A change inside the overlay (cursor / slider): black/white only.
  const Mono upd = paint(page.m1, ov, 1);
  s = refresh(gl, page, upd, true);
  checkUp("update inside", gl, page, upd, ov);
  CHECK(!s.st.greySource && !s.st.greyTarget, "update inside the overlay: black/white only (DU), got src=%d dst=%d",
        s.st.greySource, s.st.greyTarget);

  // The close by a re-rendered grey page (ink4): the glass differs from the page only inside the overlay
  // rectangles (-> GC16 over them), and not any more once the page itself changed (-> GC16 of the whole frame).
  {
    Rect al[kMaxRects];
    for (int i = 0; i < gl.n; ++i) al[i] = groupAligned(gl.rects[i]);
    CHECK(equalOutside(gl.g4.w.data(), page.g4.w.data(), al, gl.n, H, RB),
          "the glass must equal the page outside the (aligned) overlay rectangles");
    Gray other = page.g4;
    other.set(W / 2, 5, 0);  // one pixel of a different page, outside every overlay here
    bool outsideAll = true;
    for (const Overlay& o : ov) outsideAll = outsideAll && !inside(o, W / 2, 5);
    if (outsideAll && !inRects(al, gl.n, W / 2, 5))
      CHECK(!equalOutside(gl.g4.w.data(), other.w.data(), al, gl.n, H, RB), "a changed page must be seen");
  }

  // Close: the 1-bit frame is the page again.
  s = refresh(gl, page, page.m1, true);
  checkPage("close", gl, page);
  CHECK(s.st.greyTarget && s.st.restoredGroups > 0, "close must restore greys (GL16): dst=%d restored=%u",
        s.st.greyTarget, s.st.restoredGroups);
  std::printf("%-34s changed=%u restored=%u grey_src=%d grey_dst=%d\n", "close stats", s.st.changedGroups,
              s.st.restoredGroups, s.st.greySource, s.st.greyTarget);
}
}  // namespace

int main() {
  buildExpand();
  const Page page = makePage();
  // Native coordinates: native x = portrait y, native row = 683 - portrait x.
  const Overlay topBandDark{"R2 top band", 0, 0, 71, H - 1, true};
  const Overlay bottomBandDark{"R2 bottom band", 1120, 0, W - 1, H - 1, true};
  const Overlay topBandWhite{"R1 top band", 0, 0, 71, H - 1, false};
  const Overlay bottomBandWhite{"R1 bottom band", 1120, 0, W - 1, H - 1, false};
  const Overlay sheet{"panel sheet (75%)", 300, 0, W - 1, H - 1, false};
  const Overlay dialog{"dialog", 500, 200, 800, 480, false};
  const Overlay arc{"arc menu corner", 1000, 480, W - 1, H - 1, false};

  scenario("toolbar R2 (black bands)", page, {topBandDark, bottomBandDark}, true);
  scenario("toolbar R1 (white bands)", page, {topBandWhite, bottomBandWhite}, true);
  scenario("panel sheet", page, {sheet}, true);
  scenario("dialog", page, {dialog}, true);
  scenario("arc menu", page, {arc}, true);
  scenario("toolbar R2, Gray4 frame not trusted", page, {topBandDark, bottomBandDark}, false);

  // Toolbar -> panel -> toolbar -> page, in one session (the reader's dismissPanel / openOverlay paths).
  {
    std::printf("--- toolbar -> panel -> toolbar -> close\n");
    Glass gl;
    gl.g4 = page.g4;
    const std::vector<Overlay> tb{topBandDark, bottomBandDark};
    const std::vector<Overlay> pn{sheet};
    Mono m = paint(page.m1, tb, 0);
    refresh(gl, page, m, true);
    checkUp("toolbar", gl, page, m, tb);
    m = paint(page.m1, pn, 0);
    Step s = refresh(gl, page, m, true);
    checkUp("panel (toolbar gone)", gl, page, m, pn);
    CHECK(s.st.restoredGroups > 0 && s.st.greyTarget, "the toolbar's area must get the page back");
    m = paint(page.m1, tb, 2);
    refresh(gl, page, m, true);
    checkUp("toolbar again (panel gone)", gl, page, m, tb);
    refresh(gl, page, page.m1, true);
    checkPage("closed", gl, page);
  }

  // A page-sized change (a black/white page turn frame): every pixel of the text area is the new frame.
  {
    std::printf("--- page-sized change\n");
    Glass gl;
    gl.g4 = page.g4;
    Mono other = page.m1;
    for (auto& b : other.b) b = static_cast<uint8_t>(~b);
    const Step s = refresh(gl, page, other, true);
    std::printf("%-34s changed_bytes=%u of %d (> 1/3: the plain path) rects=%d\n", "inverted page", s.scan.changedBytes,
                RB * H, s.n);
    CHECK(s.scan.changedBytes * 3u > static_cast<uint32_t>(RB * H), "a page change must exceed the 1/3 threshold");
  }

  // Many scattered changes: the rectangle list stays bounded.
  {
    Glass gl;
    gl.g4 = page.g4;
    Mono m = page.m1;
    for (int k = 0; k < 400; ++k) m.set((k * 97) % W, (k * 61) % H, !m.white((k * 97) % W, (k * 61) % H));
    const Step s = refresh(gl, page, m, true);
    std::printf("%-34s rects=%d (max %d)\n", "400 scattered pixels", s.n, kMaxRects);
    CHECK(s.n >= 1 && s.n <= kMaxRects, "rect count out of range: %d", s.n);
    for (int k = 0; k < 400; ++k) {
      const int x = (k * 97) % W, y = (k * 61) % H;
      CHECK(gl.g4.get(x, y) == (m.white(x, y) ? 15 : 0), "scattered pixel %d,%d not shown", x, y);
      if (gFailures > 20) break;
    }
  }

  std::printf(gFailures ? "ghost_layers_test: %d FAILURES\n" : "ghost_layers_test: all checks passed\n", gFailures);
  return gFailures ? 1 : 0;
}
