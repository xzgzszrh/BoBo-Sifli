// SF-INPUT (U13): full-screen edge gestures with a release hint, after the official SiFli firmware
// (SiFli-EPD-Platform src/ui/ui_nav_gesture.c). Portable logic only (no SDK, no BoBo types): the SiFli app
// (app/edge_nav_sifli.cpp) feeds it logical touch points and draws the hint; tools/host/input tests it.
//
// Official behaviour (ui_nav_gesture.c, values in logical px at UI scale 100 % on the same 684 x 1216 portrait panel):
//   :3-4    SIDE_WIDTH 20, BOTTOM_HEIGHT 24, TOP_HEIGHT 64, BACK_DISTANCE 64, HOME_DISTANCE 72, HOLD_MS 350, HOLD_SLOP 12
//   :104-125 a contact starting in the left or right 20 px strip (below the 64 px header band, above the bottom
//            strip) is a Back candidate; one starting in the bottom 24 px (when Home is allowed) a Home candidate;
//            the hint is placed at the start: side 24 px in from that edge, centred on the touch row (clamped to
//            64 .. H-60-32); bottom centred, 108 px above the bottom edge
//   :129-139 forward = travel away from the edge, cross = across it; before the claim, cross > 24 and > forward
//            cancels; forward >= 24 with forward*2 > cross*3 (within 33.7 deg of the axis) claims the contact (the
//            page stops getting it)
//   :140-150 armed = forward >= 64 (side) / 72 (bottom) inside the same angle: the hint shows the action; back under
//            the distance hides it again (release = nothing)
//   :151-156 release while armed runs the action (bottom held still 350 ms = recent apps: BoBo has no such screen)
//   :57-82,168-183 hint = 60 px white circle, 1 px black border, a 3 px glyph: "<" for Back, a house for Home
// BoBo mapping: side strips = Back, bottom strip = Home, with BoBo's own meaning of
// Back / Home (the app injects BoBo's canonical left-edge / bottom-edge swipe), so every screen keeps its handling.
#pragma once

#include <cstdint>

namespace bobo::app_sifli::nav {

enum class Action : uint8_t { None, Back, Home };
enum class Edge : uint8_t { None, Left, Right, Bottom };

struct Config {
  int sidePx = 20, bottomPx = 24, topPx = 64;
  int claimPx = 24, backPx = 64, homePx = 72;
  int hintPx = 60, hintInsetPx = 24, hintBottomPx = 108, hintBottomMarginPx = 32;
};

// What the screen in front takes (decided once per contact, at its start).
struct Allow {
  bool left = true, right = true, home = true;
};

struct Box {
  int x = 0, y = 0, w = 0, h = 0;
};

class Recognizer {
 public:
  explicit Recognizer(const Config& c = Config{}) : c_(c) {}
  const Config& config() const { return c_; }

  // A contact starts (logical px, screen w x h). Returns true when it is an edge candidate.
  bool down(int x, int y, int w, int h, const Allow& a) {
    reset();
    w_ = w;
    h_ = h;
    const bool bottom = a.home && y >= h - c_.bottomPx;
    const bool inBand = y >= c_.topPx && y < h - c_.bottomPx;
    const bool left = a.left && inBand && x < c_.sidePx;
    const bool right = a.right && inBand && x >= w - c_.sidePx;
    if (!bottom && !left && !right) return false;
    edge_ = bottom ? Edge::Bottom : left ? Edge::Left : Edge::Right;
    ox_ = x;
    oy_ = y;
    const int s = c_.hintPx;
    hint_.w = hint_.h = s;
    if (edge_ == Edge::Bottom) {
      hint_.x = (w - s) / 2;
      hint_.y = h - c_.hintBottomPx;
    } else {
      hint_.x = edge_ == Edge::Right ? w - s - c_.hintInsetPx : c_.hintInsetPx;
      int hy = y - s / 2;
      const int lo = c_.topPx, hi = h - s - c_.hintBottomMarginPx;
      hint_.y = hy < lo ? lo : (hy > hi ? hi : hy);
    }
    return true;
  }

  // A sample of the contact (move or release point). Returns true when the preview changed.
  bool move(int x, int y) {
    if (edge_ == Edge::None) return false;
    const int dx = x - ox_, dy = y - oy_;
    const int forward = edge_ == Edge::Bottom ? -dy : edge_ == Edge::Right ? -dx : dx;
    const int cross = edge_ == Edge::Bottom ? abs(dx) : abs(dy);
    if (!claimed_ && cross > c_.claimPx && cross > forward) {
      const bool changed = preview_ != Action::None;
      reset();
      return changed;
    }
    if (!claimed_ && forward >= c_.claimPx && forward * 2 > cross * 3) claimed_ = true;
    const bool armed = forward >= (edge_ == Edge::Bottom ? c_.homePx : c_.backPx) && forward * 2 > cross * 3;
    const Action a = armed ? (edge_ == Edge::Bottom ? Action::Home : Action::Back) : Action::None;
    if (a == preview_) return false;
    preview_ = a;
    return true;
  }

  // The release: the action to run (None: not armed, cancelled or not an edge contact). Ends the contact.
  Action up(int x, int y) {
    if (edge_ == Edge::None) return Action::None;
    move(x, y);
    const Action a = edge_ == Edge::None ? Action::None : preview_;
    reset();
    return a;
  }

  void reset() {
    edge_ = Edge::None;
    claimed_ = false;
    preview_ = Action::None;
  }

  bool tracking() const { return edge_ != Edge::None; }
  bool claimed() const { return claimed_; }
  Action preview() const { return preview_; }
  Edge edge() const { return edge_; }
  Box hint() const { return hint_; }
  int originX() const { return ox_; }
  int originY() const { return oy_; }

 private:
  static int abs(int v) { return v < 0 ? -v : v; }
  Config c_;
  Edge edge_ = Edge::None;
  bool claimed_ = false;
  Action preview_ = Action::None;
  int ox_ = 0, oy_ = 0, w_ = 0, h_ = 0;
  Box hint_{};
};

inline const char* actionName(Action a) { return a == Action::Back ? "back" : a == Action::Home ? "home" : "none"; }
inline const char* edgeName(Edge e) {
  return e == Edge::Left ? "left" : e == Edge::Right ? "right" : e == Edge::Bottom ? "bottom" : "none";
}

// The hint as a 1-bit picture, hintPx square, row-major: ink[i] 1 = black, mask[i] 1 = drawn (0 = the page shows
// through, outside the circle). glyph: 40 x 40 1-bpp MSB-first rows, bit 0 = black (freeink::Icon format, BoBo's
// header-back arrow for Back), drawn centred; nullptr = no glyph. house: draw a 3 px house instead (Home).
inline void renderHint(int size, const uint8_t* glyph40, bool house, uint8_t* ink, uint8_t* mask) {
  const float c = (size - 1) / 2.0f, r = size / 2.0f - 0.5f;
  for (int y = 0; y < size; ++y)
    for (int x = 0; x < size; ++x) {
      const float dx = x - c, dy = y - c, d2 = dx * dx + dy * dy;
      const bool in = d2 <= r * r;
      const bool border = in && d2 > (r - 2.0f) * (r - 2.0f);  // 2 px ring (official: 1 px; e-ink needs the weight)
      mask[y * size + x] = in ? 1 : 0;
      ink[y * size + x] = border ? 1 : 0;
    }
  const int o = (size - 40) / 2;
  if (glyph40) {
    for (int y = 0; y < 40; ++y)
      for (int x = 0; x < 40; ++x)
        if (!(glyph40[y * 5 + x / 8] & (0x80 >> (x % 8)))) ink[(y + o) * size + (x + o)] = 1;
  }
  if (house) {
    // Lucide-style house in the 40 px glyph box (BoBo's icons are Lucide line icons): roof, walls, floor, door.
    struct Seg {
      float x0, y0, x1, y1;
    };
    static const Seg kHouse[] = {{6, 18, 20, 6},   {20, 6, 34, 18},  {10, 15, 10, 34}, {30, 15, 30, 34},
                                 {10, 34, 30, 34}, {16, 34, 16, 24}, {16, 24, 24, 24}, {24, 24, 24, 34}};
    const float half = 1.6f;  // 3.2 px stroke, round caps
    for (const Seg& s : kHouse) {
      const float vx = s.x1 - s.x0, vy = s.y1 - s.y0, len2 = vx * vx + vy * vy;
      for (int y = 0; y < 40; ++y)
        for (int x = 0; x < 40; ++x) {
          const float px = x + 0.5f, py = y + 0.5f;
          float t = len2 > 0 ? ((px - s.x0) * vx + (py - s.y0) * vy) / len2 : 0;
          t = t < 0 ? 0 : (t > 1 ? 1 : t);
          const float qx = s.x0 + t * vx - px, qy = s.y0 + t * vy - py;
          if (qx * qx + qy * qy <= half * half) ink[(y + o) * size + (x + o)] = 1;
        }
    }
  }
}

}  // namespace bobo::app_sifli::nav
