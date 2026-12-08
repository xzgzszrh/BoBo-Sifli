#include "ttf_text.h"

#include <rtthread.h>

#include <cmath>

// The SDK's stb_truetype_htcw.h declares its integer types only inside the
// implementation section; header-only users provide them (same widths).
typedef unsigned char stbtt_uint8;
typedef signed char stbtt_int8;
typedef unsigned short stbtt_uint16;
typedef signed short stbtt_int16;
typedef unsigned int stbtt_uint32;
typedef signed int stbtt_int32;
#include "stb_truetype_htcw.h"

namespace bobo {
namespace {

uint32_t nextCodepoint(const char*& s) {
  const auto* p = reinterpret_cast<const uint8_t*>(s);
  uint32_t cp = p[0];
  int extra = 0;
  if (cp >= 0xf0) { cp &= 0x07; extra = 3; }
  else if (cp >= 0xe0) { cp &= 0x0f; extra = 2; }
  else if (cp >= 0xc0) { cp &= 0x1f; extra = 1; }
  ++p;
  for (int i = 0; i < extra && (*p & 0xc0) == 0x80; ++i, ++p) cp = (cp << 6) | (*p & 0x3f);
  s = reinterpret_cast<const char*>(p);
  return cp;
}

}  // namespace

bool TtfText::init(const uint8_t* ttf) {
  info_ = static_cast<stbtt_fontinfo*>(rt_malloc(sizeof(stbtt_fontinfo)));
  if (!info_) return false;
  if (!stbtt_InitFont(info_, ttf, stbtt_GetFontOffsetForIndex(ttf, 0))) {
    rt_free(info_);
    info_ = nullptr;
    return false;
  }
  return true;
}

int TtfText::ascent(float pixelHeight) const {
  if (!info_) return 0;
  int a = 0, d = 0, g = 0;
  stbtt_GetFontVMetrics(info_, &a, &d, &g);
  return static_cast<int>(std::lround(a * stbtt_ScaleForPixelHeight(info_, pixelHeight)));
}

int TtfText::measure(const char* utf8, float pixelHeight) const { return layout(nullptr, 0, 0, utf8, pixelHeight, 0); }

int TtfText::draw(Gray4Canvas& canvas, int x, int baseline, const char* utf8, float pixelHeight, uint8_t ink) const {
  return layout(&canvas, x, baseline, utf8, pixelHeight, ink);
}

int TtfText::layout(Gray4Canvas* canvas, int x, int baseline, const char* utf8, float pixelHeight, uint8_t ink) const {
  if (!info_ || !utf8) return 0;
  const float scale = stbtt_ScaleForPixelHeight(info_, pixelHeight);
  float pen = static_cast<float>(x);
  uint32_t prev = 0;
  const char* s = utf8;
  while (*s) {
    const uint32_t cp = nextCodepoint(s);
    if (prev) pen += scale * static_cast<float>(stbtt_GetCodepointKernAdvance(info_, static_cast<int>(prev), static_cast<int>(cp)));
    int advance = 0, lsb = 0;
    stbtt_GetCodepointHMetrics(info_, static_cast<int>(cp), &advance, &lsb);
    if (canvas) {
      const float shift = pen - std::floor(pen);  // sub-pixel x positioning
      int x0, y0, x1, y1;
      stbtt_GetCodepointBitmapBoxSubpixel(info_, static_cast<int>(cp), scale, scale, shift, 0.0f, &x0, &y0, &x1, &y1);
      const int w = x1 - x0, h = y1 - y0;
      if (w > 0 && h > 0) {
        auto* coverage = static_cast<uint8_t*>(rt_malloc(static_cast<size_t>(w) * static_cast<size_t>(h)));
        if (coverage) {
          stbtt_MakeCodepointBitmapSubpixel(info_, coverage, w, h, w, scale, scale, shift, 0.0f, static_cast<int>(cp));
          const int ox = static_cast<int>(std::floor(pen)) + x0;
          const int oy = baseline + y0;
          for (int yy = 0; yy < h; ++yy)
            for (int xx = 0; xx < w; ++xx) canvas->blend(ox + xx, oy + yy, coverage[yy * w + xx], ink);
          rt_free(coverage);
        }
      }
    }
    pen += scale * static_cast<float>(advance);
    prev = cp;
  }
  return static_cast<int>(std::lround(pen)) - x;
}

}  // namespace bobo
