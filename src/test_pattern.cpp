#include "test_pattern.h"

#include <cmath>
#include <cstdio>

namespace bobo {
namespace {

constexpr int kMargin = 24;

void centered(Gray4Canvas& c, const TtfText& f, int baseline, const char* text, float px, uint8_t ink = 0) {
  const int w = f.measure(text, px);
  f.draw(c, (c.width() - w) / 2, baseline, text, px, ink);
}

// Anti-aliased ring: coverage from the distance to the circle of radius r.
void ring(Gray4Canvas& c, float cx, float cy, float r, float thickness, uint8_t ink) {
  const int x0 = static_cast<int>(cx - r - thickness - 2), x1 = static_cast<int>(cx + r + thickness + 2);
  const int y0 = static_cast<int>(cy - r - thickness - 2), y1 = static_cast<int>(cy + r + thickness + 2);
  for (int y = y0; y <= y1; ++y)
    for (int x = x0; x <= x1; ++x) {
      const float d = std::fabs(std::hypot(x + 0.5f - cx, y + 0.5f - cy) - r) - thickness * 0.5f;
      float a = 0.5f - d;  // 1 px wide coverage ramp
      if (a <= 0.0f) continue;
      if (a > 1.0f) a = 1.0f;
      c.blend(x, y, static_cast<uint8_t>(a * 255.0f + 0.5f), ink);
    }
}

// Anti-aliased line (distance to segment, 1 px coverage ramp).
void line(Gray4Canvas& c, float ax, float ay, float bx, float by, float width, uint8_t ink) {
  const int x0 = static_cast<int>(std::fmin(ax, bx) - width - 2), x1 = static_cast<int>(std::fmax(ax, bx) + width + 2);
  const int y0 = static_cast<int>(std::fmin(ay, by) - width - 2), y1 = static_cast<int>(std::fmax(ay, by) + width + 2);
  const float dx = bx - ax, dy = by - ay, len2 = dx * dx + dy * dy;
  for (int y = y0; y <= y1; ++y)
    for (int x = x0; x <= x1; ++x) {
      const float px = x + 0.5f - ax, py = y + 0.5f - ay;
      float t = len2 > 0 ? (px * dx + py * dy) / len2 : 0;
      t = t < 0 ? 0 : t > 1 ? 1 : t;
      const float d = std::hypot(px - t * dx, py - t * dy) - width * 0.5f;
      float a = 0.5f - d;
      if (a <= 0.0f) continue;
      if (a > 1.0f) a = 1.0f;
      c.blend(x, y, static_cast<uint8_t>(a * 255.0f + 0.5f), ink);
    }
}

constexpr uint8_t kBayer4[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

}  // namespace

CounterBox updateCounterBox(const Gray4Canvas& c) {
  const int boxW = 220, boxH = 64;
  return CounterBox{c.width() - kMargin - boxW, 1216 - kMargin - 16 - boxH - 40, boxW, boxH};
}

void drawUpdateCounter(Gray4Canvas& c, const TtfText& f, unsigned updateIndex) {
  const CounterBox b = updateCounterBox(c);
  const int boxW = b.w, boxH = b.h, x = b.x, y = b.y;
  c.fillRect(x, y, boxW, boxH, Gray4Canvas::kWhite);
  c.frameRect(x, y, boxW, boxH, 2, 4);
  char text[32];
  std::snprintf(text, sizeof(text), "update #%u", updateIndex);
  f.draw(c, x + 14, y + 44, text, 30.0f, 0);
}

void drawTestPattern(Gray4Canvas& c, const TtfText& f, unsigned updateIndex) {
  const int W = c.width();
  c.fill(Gray4Canvas::kWhite);
  c.frameRect(0, 0, W, c.height(), 4, 0);

  // Title
  centered(c, f, 96, "BoBoOS  x  SiFli", 72.0f);
  centered(c, f, 140, "SF32LB57 EPD  |  E0470A03 684x1216  |  16 gray levels", 22.0f, 3);

  // 16 gray bars with labels
  const int barsTop = 170, barsH = 130;
  const int barW = (W - 2 * kMargin) / 16;
  const int barsLeft = (W - barW * 16) / 2;
  for (int i = 0; i < 16; ++i) {
    c.fillRect(barsLeft + i * barW, barsTop, barW, barsH, static_cast<uint8_t>(i));
    char label[4];
    std::snprintf(label, sizeof(label), "%d", i);
    const int lw = f.measure(label, 18.0f);
    f.draw(c, barsLeft + i * barW + (barW - lw) / 2, barsTop + barsH - 10, label, 18.0f, i < 8 ? 15 : 0);
  }
  c.frameRect(barsLeft - 2, barsTop - 2, barW * 16 + 4, barsH + 4, 2, 0);

  // Stepped ramp (16 levels) and Bayer-dithered 256-level ramp
  const int rampW = W - 2 * kMargin;
  for (int x = 0; x < rampW; ++x) {
    const int level = x * 16 / rampW;
    for (int y = 0; y < 50; ++y) c.set(kMargin + x, 320 + y, static_cast<uint8_t>(level));
    const int v = x * 255 / (rampW - 1);  // 0..255
    for (int y = 0; y < 50; ++y) {
      const int threshold = kBayer4[y & 3][x & 3];
      int q = (v * 15) / 255;
      const int rem = (v * 15) % 255;
      if (rem * 16 / 255 > threshold && q < 15) ++q;
      c.set(kMargin + x, 380 + y, static_cast<uint8_t>(q));
    }
  }
  f.draw(c, kMargin, 450, "16-step ramp / ordered-dither ramp", 18.0f, 4);

  // Anti-aliased text, several sizes
  static const float sizes[] = {12.0f, 14.0f, 16.0f, 20.0f, 24.0f, 32.0f, 44.0f};
  int baseline = 500;
  for (float px : sizes) {
    char label[96];
    std::snprintf(label, sizeof(label), "%2d px  The quick brown fox jumps over the lazy dog", static_cast<int>(px));
    f.draw(c, kMargin, baseline, label, px, 0);
    baseline += static_cast<int>(px * 1.45f) + 6;
  }
  // Gray inks on white and white text on black
  f.draw(c, kMargin, baseline + 20, "Gray ink 4: anti-aliased edges keep 16 levels", 22.0f, 4);
  f.draw(c, kMargin, baseline + 52, "Gray ink 8: e-paper GL16 partial waveform", 22.0f, 8);
  c.fillRect(kMargin, baseline + 66, W - 2 * kMargin, 46, 0);
  f.draw(c, kMargin + 12, baseline + 100, "White on black  0123456789  BoBo", 26.0f, 15);

  // AA geometry: rings and a fan of lines
  const float cy = static_cast<float>(baseline + 230);
  for (int i = 0; i < 5; ++i) ring(c, 150.0f, cy, 30.0f + i * 18.0f, 1.0f + i * 0.75f, 0);
  for (int i = 0; i <= 12; ++i) {
    const float a = static_cast<float>(i) * 3.14159265f / 24.0f;
    line(c, 330.0f, cy + 100.0f, 330.0f + 300.0f * std::cos(a), cy + 100.0f - 300.0f * std::sin(a), 1.2f, 0);
  }

  // Footer
  char footer[96];
  std::snprintf(footer, sizeof(footer), "bobo-sifli M2  |  build %s %s", __DATE__, __TIME__);
  f.draw(c, kMargin, c.height() - kMargin - 8, footer, 16.0f, 5);
  drawUpdateCounter(c, f, updateIndex);
}

}  // namespace bobo
