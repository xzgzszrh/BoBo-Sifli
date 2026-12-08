// Anti-aliased TrueType text for the Gray4 canvas: a primary face (BoBo's
// BoBoSerifSC-Base, the ESP32 boards' built-in UI face) with a CJK fallback
// face behind it (bobo_cjk_font_ttf, now the same BoBoSerifSC-Base, standing in for the ESP32
// boards' SD system font). stb_truetype rasterizes 8-bit coverage; glyphs are
// cached in PSRAM. Bold = the coverage smeared one pixel to the right.
#pragma once

#include <cstddef>
#include <cstdint>

#include "gray4_canvas.h"

struct stbtt_fontinfo;

namespace bobo::ui {

class Fonts {
 public:
  bool init(const uint8_t* primaryTtf, const uint8_t* fallbackTtf);
  // y = top of the line box; returns the advance in pixels.
  int draw(Gray4Canvas& c, int x, int y, const char* utf8, int px, uint8_t ink, bool bold);
  int measure(const char* utf8, int px, bool bold);
  int lineHeight(int px) const;
  int ascent(int px) const;
  // First code point neither face has (0 = all drawable).
  uint32_t missing(const char* utf8) const;
  bool hasFallback() const { return faces_ > 1; }
  struct CacheStats {
    uint32_t hits = 0, misses = 0, bytes = 0;
  };
  CacheStats cacheStats() const { return stats_; }

 private:
  struct Glyph {
    uint32_t key = 0;  // face | bold | px | cp, 0 = empty
    int16_t x0 = 0, y0 = 0, w = 0, h = 0;
    int16_t advance = 0;
    uint8_t* coverage = nullptr;
  };
  static constexpr size_t kCacheSlots = 1024;

  const Glyph* glyph(uint32_t cp, int px, bool bold);
  int faceFor(uint32_t cp, int& glyphIndex) const;
  float scale(int face, int px) const;

  stbtt_fontinfo* info_[2] = {nullptr, nullptr};
  int faces_ = 0;
  int ascent_[2] = {0, 0}, descent_[2] = {0, 0}, gap_[2] = {0, 0};
  Glyph* cache_ = nullptr;
  CacheStats stats_;
};

uint32_t nextCodepoint(const char*& s);

}  // namespace bobo::ui
