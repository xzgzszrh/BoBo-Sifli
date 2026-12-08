// Minimal anti-aliased TrueType text for the M0 test pattern.
// Rasterizer: stb_truetype from the SiFli SDK (the same engine LVGL TinyTTF and
// the platform's ACPU reader-font component use), 8-bit coverage per pixel.
#pragma once

#include <cstdint>

#include "gray4_canvas.h"

struct stbtt_fontinfo;

namespace bobo {

class TtfText {
 public:
  bool init(const uint8_t* ttf);
  // Draws UTF-8 text with its baseline at `baseline`; returns the advance in px.
  int draw(Gray4Canvas& canvas, int x, int baseline, const char* utf8, float pixelHeight,
           uint8_t ink = Gray4Canvas::kBlack) const;
  int measure(const char* utf8, float pixelHeight) const;
  int ascent(float pixelHeight) const;

 private:
  int layout(Gray4Canvas* canvas, int x, int baseline, const char* utf8, float pixelHeight, uint8_t ink) const;
  stbtt_fontinfo* info_ = nullptr;
};

}  // namespace bobo
