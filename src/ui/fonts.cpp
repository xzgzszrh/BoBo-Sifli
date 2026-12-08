#include "fonts.h"

#include <cmath>
#include <cstring>

#include "bobo/mem.h"

// The SDK's stb_truetype_htcw.h declares its integer types only inside the
// implementation section; header-only users provide them (same widths).
typedef unsigned char stbtt_uint8;
typedef signed char stbtt_int8;
typedef unsigned short stbtt_uint16;
typedef signed short stbtt_int16;
typedef unsigned int stbtt_uint32;
typedef signed int stbtt_int32;
#include "stb_truetype_htcw.h"

namespace bobo::ui {

uint32_t nextCodepoint(const char*& s) {
  const auto* p = reinterpret_cast<const uint8_t*>(s);
  uint32_t cp = p[0];
  int extra = 0;
  if (cp >= 0xf0) {
    cp &= 0x07;
    extra = 3;
  } else if (cp >= 0xe0) {
    cp &= 0x0f;
    extra = 2;
  } else if (cp >= 0xc0) {
    cp &= 0x1f;
    extra = 1;
  }
  ++p;
  for (int i = 0; i < extra && (*p & 0xc0) == 0x80; ++i, ++p) cp = (cp << 6) | (*p & 0x3f);
  s = reinterpret_cast<const char*>(p);
  return cp;
}

bool Fonts::init(const uint8_t* primaryTtf, const uint8_t* fallbackTtf) {
  const uint8_t* ttf[2] = {primaryTtf, fallbackTtf};
  faces_ = 0;
  for (int i = 0; i < 2; ++i) {
    if (!ttf[i]) continue;
    auto* info = static_cast<stbtt_fontinfo*>(mem::calloc(1, sizeof(stbtt_fontinfo), mem::Internal));
    if (!info || !stbtt_InitFont(info, ttf[i], stbtt_GetFontOffsetForIndex(ttf[i], 0))) {
      mem::free(info);
      return false;
    }
    info_[faces_] = info;
    stbtt_GetFontVMetrics(info, &ascent_[faces_], &descent_[faces_], &gap_[faces_]);
    ++faces_;
  }
  cache_ = static_cast<Glyph*>(mem::calloc(kCacheSlots, sizeof(Glyph), mem::Psram));
  return faces_ > 0 && cache_;
}

float Fonts::scale(int face, int px) const { return stbtt_ScaleForPixelHeight(info_[face], static_cast<float>(px)); }

int Fonts::lineHeight(int px) const {
  if (!faces_) return px;
  const float s = scale(0, px);
  return static_cast<int>(std::lround((ascent_[0] - descent_[0] + gap_[0]) * s));
}

int Fonts::ascent(int px) const {
  if (!faces_) return px;
  const float s = scale(0, px);
  // Half the line gap above the ascent keeps text vertically centred in its line.
  return static_cast<int>(std::lround((ascent_[0] + gap_[0] / 2.0f) * s));
}

int Fonts::faceFor(uint32_t cp, int& glyphIndex) const {
  for (int f = 0; f < faces_; ++f) {
    glyphIndex = stbtt_FindGlyphIndex(info_[f], static_cast<int>(cp));
    if (glyphIndex) return f;
  }
  glyphIndex = 0;
  return -1;
}

uint32_t Fonts::missing(const char* utf8) const {
  if (!utf8) return 0;
  const char* s = utf8;
  while (*s) {
    const uint32_t cp = nextCodepoint(s);
    if (cp < 0x20) continue;
    int g;
    if (faceFor(cp, g) < 0) return cp;
  }
  return 0;
}

const Fonts::Glyph* Fonts::glyph(uint32_t cp, int px, bool bold) {
  int gi = 0;
  int face = faceFor(cp, gi);
  if (face < 0) {  // .notdef box of the primary face
    face = 0;
    gi = 0;
  }
  const uint32_t key = (static_cast<uint32_t>(face) << 31) | (bold ? 1u << 30 : 0u) |
                       (static_cast<uint32_t>(px & 0x7f) << 22) | 1u << 21 | (cp & 0x1fffffu);
  const size_t slot = ((key * 2654435761u) >> 22) & (kCacheSlots - 1);
  Glyph& g = cache_[slot];
  if (g.key == key) {
    ++stats_.hits;
    return &g;
  }
  ++stats_.misses;
  if (g.coverage) {
    stats_.bytes -= static_cast<uint32_t>(g.w) * g.h;
    mem::free(g.coverage);
  }
  g = Glyph{};
  const float s = scale(face, px);
  int adv = 0, lsb = 0;
  stbtt_GetGlyphHMetrics(info_[face], gi, &adv, &lsb);
  int x0, y0, x1, y1;
  stbtt_GetGlyphBitmapBox(info_[face], gi, s, s, &x0, &y0, &x1, &y1);
  const int w = x1 - x0, h = y1 - y0;
  g.advance = static_cast<int16_t>(std::lround(adv * s) + (bold ? 1 : 0));
  g.x0 = static_cast<int16_t>(x0);
  g.y0 = static_cast<int16_t>(y0);
  if (w > 0 && h > 0) {
    const int bw = w + (bold ? 1 : 0);
    auto* cov = static_cast<uint8_t*>(mem::calloc(static_cast<size_t>(bw) * h, 1, mem::Psram));
    if (cov) {
      stbtt_MakeGlyphBitmap(info_[face], cov, w, h, bw, s, s, gi);
      if (bold)
        for (int yy = 0; yy < h; ++yy) {
          uint8_t* row = cov + yy * bw;
          for (int xx = bw - 1; xx > 0; --xx)
            if (row[xx - 1] > row[xx]) row[xx] = row[xx - 1];
        }
      g.w = static_cast<int16_t>(bw);
      g.h = static_cast<int16_t>(h);
      g.coverage = cov;
      stats_.bytes += static_cast<uint32_t>(bw) * h;
    }
  }
  g.key = key;
  return &g;
}

int Fonts::draw(Gray4Canvas& c, int x, int y, const char* utf8, int px, uint8_t ink, bool bold) {
  if (!faces_ || !utf8) return 0;
  const int baseline = y + ascent(px);
  int pen = x;
  const char* s = utf8;
  while (*s) {
    const uint32_t cp = nextCodepoint(s);
    if (cp < 0x20) continue;
    const Glyph* g = glyph(cp, px, bold);
    if (g->coverage) {
      const int ox = pen + g->x0, oy = baseline + g->y0;
      for (int yy = 0; yy < g->h; ++yy) {
        const uint8_t* row = g->coverage + yy * g->w;
        for (int xx = 0; xx < g->w; ++xx)
          if (row[xx]) c.blend(ox + xx, oy + yy, row[xx], ink);
      }
    }
    pen += g->advance;
  }
  return pen - x;
}

int Fonts::measure(const char* utf8, int px, bool bold) {
  if (!faces_ || !utf8) return 0;
  int w = 0;
  const char* s = utf8;
  while (*s) {
    const uint32_t cp = nextCodepoint(s);
    if (cp < 0x20) continue;
    w += glyph(cp, px, bold)->advance;
  }
  return w;
}

}  // namespace bobo::ui
