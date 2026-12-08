// PORTED for bobo-sifli (M2, 2026-11-21).
// Original: src/apps/lua/LuaGfxCanvas.cpp, BoBoOS feature/26-appcore @ 19729489.
// Same Canvas semantics (font roles, icon names, radius clamping, ink rules:
// lines/frames/text/icons draw black for any non-white ink) on a Gray4 canvas:
//  - LightGray / DarkGray fills are real gray levels instead of ordered dithers;
//  - rounded corners, thick lines and text are anti-aliased (16 levels);
//  - veil() darkens the covered pixels (ESP32: every other pixel turns black);
//  - each call adds its bounding box to the dirty list the host submits.
// Icons: the unchanged generated headers of the 4.7" (Metalio E-Ink 4 Plus)
// set, src/components/icons/{listIcons,readerMenuIcons}.h @ 19729489.
#include "Gray4LuaCanvas.h"

#include <cmath>
#include <cstring>

#define FREEINK_DEVICE_METALIO_EINK4PLUS 1
#include "components/icons/listIcons.h"
#include "components/icons/readerMenuIcons.h"

namespace apps::lua {
namespace {

using bobolua::Font;
using bobolua::Ink;

bool black(const Ink ink) { return ink != Ink::White; }

struct NamedIcon {
  const char* name;
  const freeink::Icon* icon;
};
const NamedIcon kIcons[] = {
    {"folder", &icon_folder_40},      {"file", &icon_file_40},          {"file-text", &icon_file_text_40},
    {"image", &icon_image_40},        {"book", &icon_book_40},          {"library", &icon_library_40},
    {"blocks", &icon_blocks_40},      {"sun", &icon_sun_40},            {"moon", &icon_moon_40},
    {"upload", &icon_upload_40},      {"download", &icon_download_40},  {"bookmark", &icon_bookmark_40},
    {"refresh", &icon_refresh_cw_40}, {"square", &icon_checkbox_off_40}, {"home", &icon_home_40},
    {"settings", &icon_settings_40},  {"wifi", &icon_wifi_40},          {"more", &icon_rmenu_more},
    {"menu", &icon_rmenu_contents},   {"trash", &icon_rmenu_trash},     {"back", &icon_rmenu_back},
    {"notes", &icon_rmenu_notes},
};

const freeink::Icon* findIcon(const char* name) {
  if (!name) return nullptr;
  for (const auto& i : kIcons)
    if (!strcmp(i.name, name)) return i.icon;
  return nullptr;
}

uint8_t cov(float a) {
  if (a <= 0.0f) return 0;
  if (a >= 1.0f) return 255;
  return static_cast<uint8_t>(a * 255.0f + 0.5f);
}

// Coverage of pixel (px, py) by a rounded rectangle outline/fill. Corner
// circles are centred inside the box; t <= 0 means filled.
float cornerCoverage(float px, float py, float cx, float cy, float r, float t) {
  const float d = std::hypot(px - cx, py - cy);
  float outer = r + 0.5f - d;
  if (t <= 0.0f) return outer;
  const float inner = d - (r - t) + 0.5f;
  return outer < inner ? outer : inner;
}

void roundedRect(bobo::Gray4Canvas& c, int x, int y, int w, int h, int r, int t, uint8_t level) {
  if (r * 2 > w) r = w / 2;
  if (r * 2 > h) r = h / 2;
  if (r <= 0) {
    if (t <= 0)
      c.fillRect(x, y, w, h, level);
    else
      c.frameRect(x, y, w, h, t, level);
    return;
  }
  // Straight parts.
  if (t <= 0) {
    c.fillRect(x + r, y, w - 2 * r, h, level);
    c.fillRect(x, y + r, r, h - 2 * r, level);
    c.fillRect(x + w - r, y + r, r, h - 2 * r, level);
  } else {
    c.fillRect(x + r, y, w - 2 * r, t, level);
    c.fillRect(x + r, y + h - t, w - 2 * r, t, level);
    c.fillRect(x, y + r, t, h - 2 * r, level);
    c.fillRect(x + w - t, y + r, t, h - 2 * r, level);
  }
  // Four anti-aliased corners.
  const float cxs[2] = {x + r + 0.0f, x + w - r + 0.0f};
  const float cys[2] = {y + r + 0.0f, y + h - r + 0.0f};
  for (int cyi = 0; cyi < 2; ++cyi)
    for (int cxi = 0; cxi < 2; ++cxi) {
      const int bx = cxi ? x + w - r : x, by = cyi ? y + h - r : y;
      for (int yy = by; yy < by + r; ++yy)
        for (int xx = bx; xx < bx + r; ++xx) {
          const uint8_t a = cov(cornerCoverage(xx + 0.5f, yy + 0.5f, cxs[cxi], cys[cyi], static_cast<float>(r),
                                               static_cast<float>(t)));
          if (a) c.blend(xx, yy, a, level);
        }
    }
}

}  // namespace

uint8_t Gray4LuaCanvas::level(const Ink ink) const {
  switch (ink) {
    case Ink::White:
      return bobo::Gray4Canvas::kWhite;
    case Ink::LightGray:
      return config_.lightGray;
    case Ink::DarkGray:
      return config_.darkGray;
    default:
      return bobo::Gray4Canvas::kBlack;
  }
}

int Gray4LuaCanvas::px(const Font font) const {
  const int i = static_cast<int>(font);
  return i >= 0 && i < 5 ? config_.fontPx[i] : config_.fontPx[1];
}

void Gray4LuaCanvas::info(bobolua::ScreenInfo& out) {
  out.width = c_.width();
  out.height = c_.height();
  out.scalePercent = config_.scalePercent;
  out.statusBarHeight = config_.statusBarHeight;
  out.touch = config_.touch;
  out.keyMask = config_.keyMask;
  out.safe = bobolua::Rect{0, 0, out.width, out.height};
}

void Gray4LuaCanvas::clear() {
  if (!open()) return;
  c_.fill(bobo::Gray4Canvas::kWhite);
  mark(0, 0, c_.width(), c_.height());
}

void Gray4LuaCanvas::fill(const int x, const int y, const int w, const int h, const Ink ink, const int radius) {
  if (w <= 0 || h <= 0 || !open()) return;
  if (radius > 0) {
    const int r = radius * 2 > w ? w / 2 : radius * 2 > h ? h / 2 : radius;
    roundedRect(c_, x, y, w, h, r, 0, level(ink));
  } else {
    c_.fillRect(x, y, w, h, level(ink));
  }
  mark(x, y, w, h);
}

void Gray4LuaCanvas::frame(const int x, const int y, const int w, const int h, const int lineWidth, const Ink ink,
                           const int radius) {
  if (w <= 0 || h <= 0 || !open()) return;
  const uint8_t v = black(ink) ? bobo::Gray4Canvas::kBlack : bobo::Gray4Canvas::kWhite;
  const int t = lineWidth > 0 ? lineWidth : 1;
  roundedRect(c_, x, y, w, h, radius > 0 ? (radius * 2 > h ? h / 2 : radius) : 0, t, v);
  mark(x, y, w, h);
}

void Gray4LuaCanvas::line(const int x1, const int y1, const int x2, const int y2, const int lineWidth, const Ink ink) {
  if (!open()) return;
  const uint8_t v = black(ink) ? bobo::Gray4Canvas::kBlack : bobo::Gray4Canvas::kWhite;
  const float width = lineWidth > 0 ? static_cast<float>(lineWidth) : 1.0f;
  const float ax = x1 + 0.5f, ay = y1 + 0.5f, bx = x2 + 0.5f, by = y2 + 0.5f;
  const int pad = static_cast<int>(width) + 2;
  const int minx = (x1 < x2 ? x1 : x2) - pad, maxx = (x1 > x2 ? x1 : x2) + pad;
  const int miny = (y1 < y2 ? y1 : y2) - pad, maxy = (y1 > y2 ? y1 : y2) + pad;
  const float dx = bx - ax, dy = by - ay, len2 = dx * dx + dy * dy;
  for (int yy = miny; yy <= maxy; ++yy)
    for (int xx = minx; xx <= maxx; ++xx) {
      const float qx = xx + 0.5f - ax, qy = yy + 0.5f - ay;
      float s = len2 > 0 ? (qx * dx + qy * dy) / len2 : 0;
      s = s < 0 ? 0 : s > 1 ? 1 : s;
      const float d = std::hypot(qx - s * dx, qy - s * dy) - width * 0.5f;
      const uint8_t a = cov(0.5f - d);
      if (a) c_.blend(xx, yy, a, v);
    }
  mark(minx, miny, maxx - minx + 1, maxy - miny + 1);
}

void Gray4LuaCanvas::veil(const int x, const int y, const int w, const int h) {
  if (w <= 0 || h <= 0 || !open()) return;
  for (int yy = y; yy < y + h; ++yy)
    for (int xx = x; xx < x + w; ++xx) c_.set(xx, yy, static_cast<uint8_t>(c_.get(xx, yy) * 9 / 16));
  mark(x, y, w, h);
}

void Gray4LuaCanvas::bitmap(const uint8_t* bits, const int w, const int h, const int x, const int y, const Ink ink,
                            const int scale) {
  if (!bits || w <= 0 || h <= 0 || !open()) return;
  const int s = scale > 0 ? scale : 1;
  const int rowBytes = (w + 7) / 8;
  const uint8_t v = black(ink) ? bobo::Gray4Canvas::kBlack : bobo::Gray4Canvas::kWhite;
  for (int row = 0; row < h; ++row) {
    const uint8_t* line = bits + row * rowBytes;
    for (int col = 0; col < w;) {
      if (!((line[col >> 3] >> (7 - (col & 7))) & 1)) {
        ++col;
        continue;
      }
      const int start = col;
      while (col < w && ((line[col >> 3] >> (7 - (col & 7))) & 1)) ++col;
      c_.fillRect(x + start * s, y + row * s, (col - start) * s, s, v);
    }
  }
  mark(x, y, w * s, h * s);
}

int Gray4LuaCanvas::iconSize(const char* name) {
  const freeink::Icon* icon = findIcon(name);
  return icon ? icon->w : 0;
}

bool Gray4LuaCanvas::icon(const char* name, const int x, const int y, const Ink ink) {
  const freeink::Icon* icon = findIcon(name);
  if (!icon) return false;
  if (!open()) return true;
  // Icon bits: 0 = ink, 1 = leave (freeink-sdk Icon.h), rows MSB-first.
  const int rowBytes = (icon->w + 7) / 8;
  const uint8_t v = black(ink) ? bobo::Gray4Canvas::kBlack : bobo::Gray4Canvas::kWhite;
  for (int row = 0; row < icon->h; ++row) {
    const uint8_t* line = icon->bits + row * rowBytes;
    for (int col = 0; col < icon->w;) {
      if ((line[col >> 3] >> (7 - (col & 7))) & 1) {
        ++col;
        continue;
      }
      const int start = col;
      while (col < icon->w && !((line[col >> 3] >> (7 - (col & 7))) & 1)) ++col;
      c_.fillRect(x + start, y + row, col - start, 1, v);
    }
  }
  mark(x, y, icon->w, icon->h);
  return true;
}

int Gray4LuaCanvas::text(const Font font, const int x, const int y, const char* utf8, const Ink ink, const bool bold) {
  if (!utf8 || !*utf8) return 0;
  const int size = px(font);
  if (!open()) return fonts_.measure(utf8, size, bold);
  const uint8_t v = black(ink) ? bobo::Gray4Canvas::kBlack : bobo::Gray4Canvas::kWhite;
  const int adv = fonts_.draw(c_, x, y, utf8, size, v, bold);
  // Glyphs may overhang their advance a little (italics-free faces: 2 px is plenty).
  mark(x - 2, y, adv + 4, fonts_.lineHeight(size) + 2);
  return adv;
}

int Gray4LuaCanvas::measure(const Font font, const char* utf8, const bool bold) {
  return utf8 && *utf8 ? fonts_.measure(utf8, px(font), bold) : 0;
}

int Gray4LuaCanvas::lineHeight(const Font font) { return fonts_.lineHeight(px(font)); }

uint32_t Gray4LuaCanvas::missingGlyph(const Font, const char* utf8) { return fonts_.missing(utf8); }

// The CJK fallback face plays the ESP32 boards' SD system font.
bool Gray4LuaCanvas::systemFont() { return fonts_.hasFallback(); }

}  // namespace apps::lua
