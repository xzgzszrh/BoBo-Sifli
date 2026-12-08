// Rectangles drawn since the last commit (what bobo::display submits).
// Up to kMax boxes; beyond that the two whose union grows least are merged.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "bobo/display.h"

namespace bobo::ui {

class DirtyList {
 public:
  static constexpr size_t kMax = 12;

  void clear() { n_ = 0; }
  bool empty() const { return n_ == 0; }
  size_t size() const { return n_; }
  const display::Rect* data() const { return r_; }

  void add(int x, int y, int w, int h, int screenW, int screenH) {
    if (w <= 0 || h <= 0) return;
    int x0 = std::max(x, 0), y0 = std::max(y, 0);
    int x1 = std::min(x + w, screenW), y1 = std::min(y + h, screenH);
    if (x0 >= x1 || y0 >= y1) return;
    display::Rect r{static_cast<int16_t>(x0), static_cast<int16_t>(y0), static_cast<int16_t>(x1 - x0),
                    static_cast<int16_t>(y1 - y0)};
    for (size_t i = 0; i < n_; ++i)
      if (contains(r_[i], r)) return;
    if (n_ < kMax) {
      r_[n_++] = r;
      return;
    }
    // Merge the new box into the existing one that grows least.
    size_t best = 0;
    int64_t bestGrow = INT64_MAX;
    for (size_t i = 0; i < n_; ++i) {
      const int64_t grow = area(unite(r_[i], r)) - area(r_[i]);
      if (grow < bestGrow) bestGrow = grow, best = i;
    }
    r_[best] = unite(r_[best], r);
  }

 private:
  static int64_t area(const display::Rect& r) { return static_cast<int64_t>(r.w) * r.h; }
  static bool contains(const display::Rect& a, const display::Rect& b) {
    return b.x >= a.x && b.y >= a.y && b.x + b.w <= a.x + a.w && b.y + b.h <= a.y + a.h;
  }
  static display::Rect unite(const display::Rect& a, const display::Rect& b) {
    const int x0 = std::min(a.x, b.x), y0 = std::min(a.y, b.y);
    const int x1 = std::max(a.x + a.w, b.x + b.w), y1 = std::max(a.y + a.h, b.y + b.h);
    return display::Rect{static_cast<int16_t>(x0), static_cast<int16_t>(y0), static_cast<int16_t>(x1 - x0),
                         static_cast<int16_t>(y1 - y0)};
  }
  display::Rect r_[kMax];
  size_t n_ = 0;
};

}  // namespace bobo::ui
