// SF-INPUT host test: app/edge_nav.h (the official firmware's edge gestures on BoBo SiFli) - zones, claim, arm,
// cancel, hint placement, the hint picture, and that every gesture it acts on is one BoBo itself already calls
// Back / Home (freeink::ui::edgeSwipe, FreeInkUICore.h, copied below) where BoBo had that gesture.
#include <cmath>
#include <cstdio>

#include "edge_nav.h"

using namespace bobo::app_sifli::nav;

namespace {
int g_fail = 0;
#define CHECK(c)                                                 \
  do {                                                           \
    if (!(c)) {                                                  \
      std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
      ++g_fail;                                                  \
    }                                                            \
  } while (0)

constexpr int W = 684, H = 1216;

// freeink-sdk libs/ui/FreeInkUI/include/FreeInkUICore.h edgeSwipe() (snapshot port-c15b013c), Left/Bottom only.
bool sdkEdgeLeft(int sx, int sy, int ex, int ey, float frac = 0.25f) {
  const int dx = ex - sx, dy = ey - sy;
  return sx <= static_cast<int>(W * frac) && dx > 0 && (dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy);
}
bool sdkEdgeBottom(int sx, int sy, int ex, int ey, float frac = 0.14f) {
  const int dx = ex - sx, dy = ey - sy;
  return sy >= H - static_cast<int>(H * frac) && dy < 0 && (dy < 0 ? -dy : dy) > (dx < 0 ? -dx : dx);
}

// A straight drag from (x0,y0) to (x1,y1) in n steps; returns the release action and whether it was claimed.
Action drag(Recognizer& r, int x0, int y0, int x1, int y1, bool* claimed = nullptr, const Allow& a = Allow{},
            int n = 12) {
  if (!r.down(x0, y0, W, H, a)) {
    if (claimed) *claimed = false;
    return Action::None;
  }
  bool cl = false;
  for (int i = 1; i <= n; ++i) {
    r.move(x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * i / n);
    cl = cl || r.claimed();
  }
  if (claimed) *claimed = cl;
  return r.up(x1, y1);
}
}  // namespace

int main() {
  Recognizer r;
  std::printf("[1] official zones and distances\n");
  CHECK(drag(r, 10, 600, 100, 600) == Action::Back);   // left strip, 90 px right
  CHECK(drag(r, 675, 600, 590, 600) == Action::Back);  // right strip, 85 px left ("左滑")
  CHECK(drag(r, 342, 1210, 342, 1120) == Action::Home);  // bottom strip, 90 px up
  CHECK(drag(r, 10, 600, 70, 600) == Action::None);    // 60 < 64: not armed
  CHECK(drag(r, 10, 600, 74, 600) == Action::Back);    // 64: armed
  CHECK(drag(r, 342, 1210, 342, 1140) == Action::None);  // 70 < 72
  CHECK(drag(r, 342, 1210, 342, 1138) == Action::Home);  // 72
  CHECK(drag(r, 25, 600, 200, 600) == Action::None);   // starts outside the 20 px strip
  CHECK(drag(r, 5, 30, 200, 30) == Action::None);      // in the header band (y < 64)
  CHECK(drag(r, 5, 1200, 200, 1200) == Action::None);  // side x but in the bottom strip, moving sideways
  std::printf("[2] angle: claim within 33.7 deg of the axis; cross first cancels\n");
  {
    bool cl = false;
    CHECK(drag(r, 10, 600, 110, 660, &cl) == Action::Back && cl);  // 31 deg
    CHECK(drag(r, 10, 600, 110, 680, &cl) == Action::None);       // 38.7 deg
    CHECK(drag(r, 10, 600, 40, 650, &cl) == Action::None && !cl);  // mostly vertical: cancelled before claim
  }
  std::printf("[3] back under the distance hides the hint; release = nothing\n");
  {
    CHECK(r.down(10, 600, W, H, Allow{}));
    CHECK(r.move(40, 600) == false && r.claimed() && r.preview() == Action::None);
    CHECK(r.move(90, 600) && r.preview() == Action::Back);
    CHECK(r.move(50, 600) && r.preview() == Action::None);
    CHECK(r.up(30, 600) == Action::None);
    CHECK(!r.tracking());
  }
  std::printf("[4] what the screen allows (reader: no side Back; Home screen: nothing)\n");
  {
    Allow reader;
    reader.left = reader.right = false;
    CHECK(drag(r, 10, 600, 100, 600, nullptr, reader) == Action::None);
    CHECK(drag(r, 675, 600, 590, 600, nullptr, reader) == Action::None);
    CHECK(drag(r, 342, 1210, 342, 1120, nullptr, reader) == Action::Home);
    Allow home;
    home.left = home.right = home.home = false;
    CHECK(drag(r, 342, 1210, 342, 1120, nullptr, home) == Action::None);
  }
  std::printf("[5] hint placement (official: side 24 px in, row-centred, clamped; bottom centred, 108 up)\n");
  {
    r.down(10, 600, W, H, Allow{});
    Box b = r.hint();
    CHECK(b.x == 24 && b.y == 570 && b.w == 60 && b.h == 60);
    r.down(675, 70, W, H, Allow{});
    b = r.hint();
    CHECK(b.x == W - 60 - 24 && b.y == 64);
    r.down(675, 1180, W, H, Allow{});
    b = r.hint();
    CHECK(b.y == H - 60 - 32);
    r.down(342, 1210, W, H, Allow{});
    b = r.hint();
    CHECK(b.x == (W - 60) / 2 && b.y == H - 108);
    r.reset();
  }
  std::printf("[6] every Back / Home acted on is BoBo's own Back / Home at release (left / bottom edges)\n");
  {
    long acted = 0, notBoBo = 0, grid = 0;
    for (int sx = 0; sx < 20; sx += 3)
      for (int sy = 64; sy < H - 24; sy += 97)
        for (int len = 20; len <= 400; len += 20)
          for (int deg = -60; deg <= 60; deg += 3) {
            const double a = deg * 3.14159265 / 180.0;
            const int ex = sx + static_cast<int>(len * std::cos(a)), ey = sy + static_cast<int>(len * std::sin(a));
            ++grid;
            if (drag(r, sx, sy, ex, ey) == Action::Back) {
              ++acted;
              if (!sdkEdgeLeft(sx, sy, ex, ey)) ++notBoBo;
            }
          }
    for (int sx = 0; sx < W; sx += 37)
      for (int sy = H - 24; sy < H; sy += 5)
        for (int len = 20; len <= 400; len += 20)
          for (int deg = -150; deg <= -30; deg += 3) {
            const double a = deg * 3.14159265 / 180.0;
            const int ex = sx + static_cast<int>(len * std::cos(a)), ey = sy + static_cast<int>(len * std::sin(a));
            ++grid;
            if (drag(r, sx, sy, ex, ey) == Action::Home) {
              ++acted;
              if (!sdkEdgeBottom(sx, sy, ex, ey)) ++notBoBo;
            }
          }
    std::printf("  grid %ld, acted %ld, not BoBo's own %ld\n", grid, acted, notBoBo);
    CHECK(acted > 0);
    CHECK(notBoBo == 0);
  }
  std::printf("[7] mid-screen swipes (page turns, lists) are never edge gestures\n");
  {
    long n = 0, hit = 0;
    for (int sx = 20; sx < W - 20; sx += 23)
      for (int sy = 64; sy < H - 24; sy += 61)
        for (int deg = 0; deg < 360; deg += 15) {
          const double a = deg * 3.14159265 / 180.0;
          ++n;
          if (drag(r, sx, sy, sx + static_cast<int>(300 * std::cos(a)), sy + static_cast<int>(300 * std::sin(a))) !=
              Action::None)
            ++hit;
        }
    std::printf("  %ld swipes, %ld edge actions\n", n, hit);
    CHECK(hit == 0);
  }
  std::printf("[8] the hint picture\n");
  {
    uint8_t ink[60 * 60], mask[60 * 60];
    static uint8_t arrow[40 * 5];
    for (auto& b : arrow) b = 0xFF;
    for (int x = 8; x < 32; ++x) arrow[19 * 5 + x / 8] &= static_cast<uint8_t>(~(0x80 >> (x % 8)));  // a bar
    renderHint(60, arrow, false, ink, mask);
    int in = 0, black = 0;
    for (int i = 0; i < 3600; ++i) {
      in += mask[i];
      black += ink[i];
      if (ink[i]) CHECK(mask[i]);
    }
    std::printf("  circle %d px (pi r^2 = %.0f), black %d\n", in, 3.14159 * 29.5 * 29.5, black);
    CHECK(std::abs(in - 2734) < 120);
    CHECK(!mask[0] && !mask[59] && !mask[59 * 60] && mask[30 * 60 + 30]);
    CHECK(ink[(19 + 10) * 60 + 30] == 1);  // the glyph's bar, centred
    renderHint(60, nullptr, true, ink, mask);
    int house = 0;
    for (int y = 10; y < 50; ++y)
      for (int x = 10; x < 50; ++x) house += ink[y * 60 + x];
    std::printf("  house glyph %d px\n", house);
    CHECK(house > 150 && house < 900);
  }
  std::printf("%s (%d failures)\n", g_fail ? "FAILED" : "PASSED", g_fail);
  return g_fail ? 1 : 0;
}
