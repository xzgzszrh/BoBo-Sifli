// PORTED for bobo-sifli (M2, 2026-11-21).
// Original: src/apps/lua/LuaGfxCanvas.h, BoBoOS feature/26-appcore @ 19729489
// (wt\26-appcore). Change: bobolua::Canvas on a 4-bit Gray4 canvas + TrueType
// faces instead of GfxRenderer (1-bit frame + EpdFont), and every drawing call
// records its bounding box so the host can submit only the dirty rectangles.
// The ESP32 side can adopt the same shape once GfxRenderer gets a Gray4 target
// (port step 3).
#pragma once

#include <BoboLua.h>

#include "gray4_canvas.h"
#include "ui/dirty.h"
#include "ui/fonts.h"

namespace apps::lua {

class Gray4LuaCanvas final : public bobolua::Canvas {
 public:
  struct Config {
    int statusBarHeight = 0;
    bool touch = true;
    uint32_t keyMask = 0;
    int scalePercent = 100;
    // Pixel sizes of the faces: Small, Body, Title, Digits, DigitsLarge.
    int fontPx[5] = {20, 24, 30, 40, 56};
    // Gray levels of the two "dither" inks (ESP32: ordered dithers on 1 bpp).
    uint8_t lightGray = 12, darkGray = 6;
  };
  // gate(ctx) runs before every drawing call: false drops it (another screen
  // covers the app; it gets a redraw event when it is back).
  using Gate = bool (*)(void* ctx);

  Gray4LuaCanvas(bobo::Gray4Canvas& canvas, bobo::ui::Fonts& fonts, bobo::ui::DirtyList& dirty, const Config& config,
                 Gate gate = nullptr, void* gateCtx = nullptr)
      : c_(canvas), fonts_(fonts), dirty_(dirty), config_(config), gate_(gate), gateCtx_(gateCtx) {}

  void info(bobolua::ScreenInfo& out) override;
  void clear() override;
  void fill(int x, int y, int w, int h, bobolua::Ink ink, int radius) override;
  void frame(int x, int y, int w, int h, int lineWidth, bobolua::Ink ink, int radius) override;
  void line(int x1, int y1, int x2, int y2, int lineWidth, bobolua::Ink ink) override;
  void veil(int x, int y, int w, int h) override;
  void bitmap(const uint8_t* bits, int w, int h, int x, int y, bobolua::Ink ink, int scale) override;
  bool icon(const char* name, int x, int y, bobolua::Ink ink) override;
  int iconSize(const char* name) override;
  int text(bobolua::Font font, int x, int y, const char* utf8, bobolua::Ink ink, bool bold) override;
  int measure(bobolua::Font font, const char* utf8, bool bold) override;
  int lineHeight(bobolua::Font font) override;
  uint32_t missingGlyph(bobolua::Font font, const char* utf8) override;
  bool systemFont() override;

 private:
  bool open() { return !gate_ || gate_(gateCtx_); }
  void mark(int x, int y, int w, int h) { dirty_.add(x, y, w, h, c_.width(), c_.height()); }
  uint8_t level(bobolua::Ink ink) const;
  int px(bobolua::Font font) const;

  bobo::Gray4Canvas& c_;
  bobo::ui::Fonts& fonts_;
  bobo::ui::DirtyList& dirty_;
  Config config_;
  Gate gate_;
  void* gateCtx_;
};

}  // namespace apps::lua
