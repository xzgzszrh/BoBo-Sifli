// SF-M4: FreeInkUI DrawTarget on the SiFli Gray4 frame (see ink_target.h).
#include "ink_target.h"

#include <EpdFontFamily.h>
#include <Utf8.h>

#include <algorithm>
#include <cmath>

#include "gray4_canvas.h"
#include "ui/dirty.h"

namespace bobo::uispike {

using namespace freeink::ui;

namespace {

// Paper/ink levels of the Gray4 frame (0 = black, 15 = white).
uint8_t level(Color c) {
  switch (c) {
    case Color::White: return 15;
    case Color::LightGray: return 11;
    case Color::DarkGray: return 5;
    case Color::Black: return 0;
    default: return 15;
  }
}

bool visible(const Paint& p) { return p.kind != PaintKind::None && p.color != Color::Transparent; }

// Rounded-rect row inset for a corner radius r at row dy from the edge.
int cornerInset(int r, int dy) {
  if (r <= 0 || dy >= r) return 0;
  const float d = static_cast<float>(r) - static_cast<float>(dy) - 0.5f;
  return static_cast<int>(static_cast<float>(r) - std::sqrt(std::max(0.0f, static_cast<float>(r * r) - d * d)) + 0.5f);
}

}  // namespace

void InkTarget::setFont(FontId id, const EpdFontFamily* f) {
  if (id < kMaxFonts) fonts_[id] = f;
}

const EpdFontFamily* InkTarget::family(FontId id) const {
  const EpdFontFamily* f = id < kMaxFonts ? fonts_[id] : nullptr;
  return f ? f : fonts_[1];
}

void InkTarget::mark(int x, int y, int w, int h) { d_.add(x, y, w, h, c_.width(), c_.height()); }

Size InkTarget::measureText(FontId font, const char* text, TextStyle) const {
  const EpdFontFamily* f = family(font);
  if (!f || !text) return Size{0, lineHeight(font)};
  // EpdFont advances are 12.4 fixed point, kerning 4.4: same accumulator as GfxRenderer.
  int32_t x16 = 0;
  uint32_t prev = 0;
  const char* p = text;
  while (*p) {
    const unsigned char* u = reinterpret_cast<const unsigned char*>(p);
    uint32_t cp = utf8NextCodepoint(&u);
    p = reinterpret_cast<const char*>(u);
    if (!cp) break;
    cp = f->applyLigatures(cp, p);
    if (prev) x16 += f->getKerning(prev, cp);
    const EpdGlyph* g = f->getGlyph(cp);
    if (g) x16 += g->advanceX;
    prev = cp;
  }
  return Size{static_cast<int16_t>((x16 + 8) >> 4), lineHeight(font)};
}

int16_t InkTarget::lineHeight(FontId font) const {
  const EpdFontFamily* f = family(font);
  return f && f->getData() ? f->getData()->advanceY : 16;
}

void InkTarget::fill(Rect r, Paint paint, uint8_t radius, uint8_t corners) {
  if (!visible(paint) || r.empty()) return;
  const uint8_t v = level(paint.color);
  const int rad = std::min<int>(radius, std::min(r.width, r.height) / 2);
  for (int dy = 0; dy < r.height; ++dy) {
    int l = 0, rr = 0;
    if (rad) {
      if (dy < rad) {
        if (corners & CornerTopLeft) l = cornerInset(rad, dy);
        if (corners & CornerTopRight) rr = cornerInset(rad, dy);
      } else if (dy >= r.height - rad) {
        const int e = r.height - 1 - dy;
        if (corners & CornerBottomLeft) l = cornerInset(rad, e);
        if (corners & CornerBottomRight) rr = cornerInset(rad, e);
      }
    }
    c_.fillRect(r.x + l, r.y + dy, r.width - l - rr, 1, v);
  }
  mark(r.x, r.y, r.width, r.height);
}

void InkTarget::stroke(Rect r, Paint paint, uint8_t width, uint8_t radius, uint8_t corners) {
  if (!visible(paint) || r.empty() || !width) return;
  (void)radius;
  (void)corners;
  c_.frameRect(r.x, r.y, r.width, r.height, width, level(paint.color));
  mark(r.x, r.y, r.width, r.height);
}

void InkTarget::line(Point a, Point b, uint8_t width, Paint paint) {
  if (!visible(paint)) return;
  const uint8_t v = level(paint.color);
  const int w = std::max<int>(1, width);
  if (a.y == b.y || a.x == b.x) {
    const int x0 = std::min(a.x, b.x), y0 = std::min(a.y, b.y);
    const int lw = a.y == b.y ? std::abs(b.x - a.x) + 1 : w;
    const int lh = a.y == b.y ? w : std::abs(b.y - a.y) + 1;
    c_.fillRect(x0, y0, lw, lh, v);
    mark(x0, y0, lw, lh);
    return;
  }
  int x0 = a.x, y0 = a.y;
  const int dx = std::abs(b.x - a.x), sx = a.x < b.x ? 1 : -1, dy = -std::abs(b.y - a.y), sy = a.y < b.y ? 1 : -1;
  int err = dx + dy;
  for (;;) {
    c_.fillRect(x0 - w / 2, y0 - w / 2, w, w, v);
    if (x0 == b.x && y0 == b.y) break;
    const int e2 = 2 * err;
    if (e2 >= dy) err += dy, x0 += sx;
    if (e2 <= dx) err += dx, y0 += sy;
  }
  mark(std::min(a.x, b.x) - w, std::min(a.y, b.y) - w, std::abs(b.x - a.x) + 2 * w + 1, std::abs(b.y - a.y) + 2 * w + 1);
}

void InkTarget::triangle(Point a, Point b, Point c, Paint paint) {
  if (!visible(paint)) return;
  const uint8_t v = level(paint.color);
  const int x0 = std::min({a.x, b.x, c.x}), x1 = std::max({a.x, b.x, c.x});
  const int y0 = std::min({a.y, b.y, c.y}), y1 = std::max({a.y, b.y, c.y});
  const auto edge = [](Point p, Point q, int x, int y) { return (q.x - p.x) * (y - p.y) - (q.y - p.y) * (x - p.x); };
  for (int y = y0; y <= y1; ++y)
    for (int x = x0; x <= x1; ++x) {
      const int e0 = edge(a, b, x, y), e1 = edge(b, c, x, y), e2 = edge(c, a, x, y);
      if ((e0 >= 0 && e1 >= 0 && e2 >= 0) || (e0 <= 0 && e1 <= 0 && e2 <= 0)) c_.set(x, y, v);
    }
  mark(x0, y0, x1 - x0 + 1, y1 - y0 + 1);
}

void InkTarget::bitmap(Rect rect, BitmapRef bmp, BitmapMode mode, Paint fg, Rotation rotation) {
  if (!visible(fg) || !bmp) return;
  const uint8_t v = level(fg.color);
  forEachBitmapPixel(rect, bmp, mode, [&](int x, int y) { c_.set(x, y, v); }, rotation);
  mark(rect.x, rect.y, rect.width, rect.height);
}

void InkTarget::text(Rect rect, const char* text, TextStyle style) {
  layoutText(*this, rect, text, style, [&](const char* run, Rect r) { drawRun(run, r, style); });
}

// One laid-out line: baseline = line top + ascender; 4-bit glyph coverage (0 white .. 15 black,
// two pixels per byte, high nibble first, row-major over the glyph box) blended over the frame.
void InkTarget::drawRun(const char* text, Rect r, TextStyle style) {
  const EpdFontFamily* f = family(style.font);
  if (!f || !text) return;
  const EpdFontData* data = f->getData();
  if (!data) return;
  const uint8_t ink = style.inverted ? 15 : level(style.color);
  const int baseline = r.y + data->ascender;
  int32_t x16 = static_cast<int32_t>(r.x) << 4;
  uint32_t prev = 0;
  const char* p = text;
  int minX = r.x, maxX = r.x;
  while (*p) {
    const unsigned char* u = reinterpret_cast<const unsigned char*>(p);
    uint32_t cp = utf8NextCodepoint(&u);
    p = reinterpret_cast<const char*>(u);
    if (!cp) break;
    cp = f->applyLigatures(cp, p);
    if (prev) x16 += f->getKerning(prev, cp);
    prev = cp;
    const EpdGlyph* g = f->getGlyph(cp);
    if (!g) continue;
    const uint8_t* bm = data->vectorBitmapHandler ? data->vectorBitmapHandler(data->glyphMissCtx, g)
                                                  : (data->bitmap ? data->bitmap + g->dataOffset : nullptr);
    const int gx = ((x16 + 8) >> 4) + g->left;
    const int gy = baseline - g->top;
    if (bm && g->width && g->height) {
      for (int yy = 0; yy < g->height; ++yy)
        for (int xx = 0; xx < g->width; ++xx) {
          const int i = yy * g->width + xx;
          uint8_t cov;
          if (data->is4Bit) {
            cov = static_cast<uint8_t>(((bm[i >> 1] >> ((i & 1) ? 0 : 4)) & 15u) * 17u);
          } else if (data->is2Bit) {
            cov = static_cast<uint8_t>(((bm[i >> 2] >> ((3 - (i & 3)) * 2)) & 3u) * 85u);
          } else {
            cov = ((bm[i >> 3] >> (7 - (i & 7))) & 1u) ? 255 : 0;
          }
          c_.blend(gx + xx, gy + yy, cov, ink);
        }
      ++glyphs_;
      minX = std::min(minX, gx);
      maxX = std::max(maxX, gx + g->width);
    }
    x16 += g->advanceX;
  }
  maxX = std::max(maxX, static_cast<int>((x16 + 8) >> 4));
  mark(minX, r.y, maxX - minX + 1, r.height);
}

}  // namespace bobo::uispike
