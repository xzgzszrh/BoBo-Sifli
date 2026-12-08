// 4-bit grayscale canvas: portrait drawing coordinates (684 x 1216 on the SF32LB57 EPD board) over the panel's
// native 4 bpp frame (bobo::display Format::Gray4, 1216 x 684 landscape, SF-M6 / feature/port 06c52b11).
//
// Frame layout (what the driver takes without a transpose, epd_display_queue_chunk_gray4n): native row r, column
// c; two pixels per byte, even column in the low nibble; 0 = black, 15 = white; stride = nativeWidth / 2.
// Portrait (x, y) is native column y, row (portraitW - 1 - x) - the mapping display.cpp and the touch backend use.
// Drawing code (the light-app canvas, the language page's FreeInkUI target, the launcher) keeps its portrait
// coordinates; dirty rectangles go to submit() through toNative().
#pragma once

#include <cstddef>
#include <cstdint>

#include "bobo/display.h"

namespace bobo {

class Gray4Canvas {
 public:
  static constexpr uint8_t kBlack = 0;
  static constexpr uint8_t kWhite = 15;

  // pixels: the native frame; width/height: the portrait size (the native frame is height x width).
  Gray4Canvas(uint8_t* pixels, int width, int height)
      : px_(pixels), w_(width), h_(height), stride_((height + 1) / 2) {}

  int width() const { return w_; }
  int height() const { return h_; }
  size_t bytes() const { return static_cast<size_t>(stride_) * static_cast<size_t>(w_); }

  void fill(uint8_t level) {
    const uint8_t v = static_cast<uint8_t>((level & 15u) | ((level & 15u) << 4));
    for (size_t i = 0; i < bytes(); ++i) px_[i] = v;
  }

  uint8_t get(int x, int y) const {
    if (x < 0 || y < 0 || x >= w_ || y >= h_) return kWhite;
    const uint8_t b = px_[(w_ - 1 - x) * stride_ + y / 2];
    return (y & 1) ? static_cast<uint8_t>(b >> 4) : static_cast<uint8_t>(b & 15u);
  }

  void set(int x, int y, uint8_t level) {
    if (x < 0 || y < 0 || x >= w_ || y >= h_) return;
    uint8_t& b = px_[(w_ - 1 - x) * stride_ + y / 2];
    level &= 15u;
    b = (y & 1) ? static_cast<uint8_t>((b & 0x0fu) | (level << 4)) : static_cast<uint8_t>((b & 0xf0u) | level);
  }

  // A portrait rectangle is a native rectangle: rows (w-1-x1 .. w-1-x0), columns (y0 .. y1); whole bytes in the
  // middle of each native row.
  void fillRect(int x, int y, int w, int h, uint8_t level) {
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > w_ ? w_ : x + w, y1 = y + h > h_ ? h_ : y + h;
    if (x0 >= x1 || y0 >= y1) return;
    level &= 15u;
    const uint8_t both = static_cast<uint8_t>(level | (level << 4));
    for (int r = w_ - x1; r <= w_ - 1 - x0; ++r) {
      uint8_t* row = px_ + r * stride_;
      int c = y0;
      if (c & 1) {
        row[c / 2] = static_cast<uint8_t>((row[c / 2] & 0x0fu) | (level << 4));
        ++c;
      }
      for (; c + 1 < y1; c += 2) row[c / 2] = both;
      if (c < y1) row[c / 2] = static_cast<uint8_t>((row[c / 2] & 0xf0u) | level);
    }
  }

  void frameRect(int x, int y, int w, int h, int t, uint8_t level) {
    fillRect(x, y, w, t, level);
    fillRect(x, y + h - t, w, t, level);
    fillRect(x, y, t, h, level);
    fillRect(x + w - t, y, t, h, level);
  }

  // Composite an 8-bit coverage value of `ink` (0..15) over the pixel. The
  // blend happens in 8-bit space and is quantized once with rounding, so the
  // edge keeps all 16 levels (no 2-bit truncation as in our 1-bit+planes path).
  void blend(int x, int y, uint8_t coverage, uint8_t ink) {
    if (!coverage) return;
    const unsigned bg = get(x, y) * 17u;
    const unsigned fg = (ink & 15u) * 17u;
    const unsigned v = (bg * (255u - coverage) + fg * coverage + 127u) / 255u;
    set(x, y, static_cast<uint8_t>((v * 15u + 127u) / 255u));
  }

  // A portrait rectangle (drawing / dirty-list coordinates) in the native frame's coordinates (submit()).
  display::Rect toNative(const display::Rect& r) const {
    return display::Rect{r.y, static_cast<int16_t>(w_ - r.x - r.w), r.h, r.w};
  }

 private:
  uint8_t* px_;
  int w_, h_, stride_;
};

}  // namespace bobo
