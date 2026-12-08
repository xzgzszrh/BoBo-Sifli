// SF-M4: FreeInkUI DrawTarget on the SiFli Gray4 panel frame - the SiFli counterpart of
// freeink-sdk's FreeInkUIGfxRenderer.h (which needs GfxRenderer -> HalDisplay -> Arduino/ESP32 and
// does not compile here). Text is drawn from BoBo's own font code:
// EpdFontFamily/EpdFont glyphs rasterized by TtfEpdFont (FreeInkFont/FreeType), 16 coverage levels.
// Every primitive records its rectangle in the dirty list the panel submits (M2 path).
#pragma once

#include <FreeInkUICore.h>

#include <cstdint>

class EpdFontFamily;

namespace bobo {
class Gray4Canvas;
namespace ui {
class DirtyList;
}
}  // namespace bobo

namespace bobo::uispike {

class InkTarget final : public freeink::ui::DrawTarget {
 public:
  static constexpr int kMaxFonts = 4;
  InkTarget(Gray4Canvas& canvas, ui::DirtyList& dirty) : c_(canvas), d_(dirty) {}

  void setFont(freeink::ui::FontId id, const EpdFontFamily* family);

  freeink::ui::Size measureText(freeink::ui::FontId font, const char* text,
                                freeink::ui::TextStyle style) const override;
  int16_t lineHeight(freeink::ui::FontId font) const override;
  void fill(freeink::ui::Rect rect, freeink::ui::Paint paint, uint8_t radius = 0,
            uint8_t corners = freeink::ui::CornersAll) override;
  void stroke(freeink::ui::Rect rect, freeink::ui::Paint paint, uint8_t width, uint8_t radius = 0,
              uint8_t corners = freeink::ui::CornersAll) override;
  void line(freeink::ui::Point from, freeink::ui::Point to, uint8_t width, freeink::ui::Paint paint) override;
  void triangle(freeink::ui::Point a, freeink::ui::Point b, freeink::ui::Point c, freeink::ui::Paint paint) override;
  void text(freeink::ui::Rect rect, const char* text, freeink::ui::TextStyle style) override;
  void bitmap(freeink::ui::Rect rect, freeink::ui::BitmapRef bitmap, freeink::ui::BitmapMode mode,
              freeink::ui::Paint foreground, freeink::ui::Rotation rotation) override;

  uint32_t glyphsDrawn() const { return glyphs_; }

 private:
  const EpdFontFamily* family(freeink::ui::FontId id) const;
  void drawRun(const char* text, freeink::ui::Rect rect, freeink::ui::TextStyle style);
  void mark(int x, int y, int w, int h);
  Gray4Canvas& c_;
  ui::DirtyList& d_;
  const EpdFontFamily* fonts_[kMaxFonts] = {};
  uint32_t glyphs_ = 0;
};

}  // namespace bobo::uispike
