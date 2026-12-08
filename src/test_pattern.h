#pragma once

#include "gray4_canvas.h"
#include "ttf_text.h"

namespace bobo {

// BoBo M0 test pattern for the 684x1216 portrait panel: title, 16 gray bars,
// stepped and dithered ramps, anti-aliased text at several sizes, AA rings.
void drawTestPattern(Gray4Canvas& canvas, const TtfText& font, unsigned updateIndex);

// Changes only the counter box (exercises the partial GL16 path).
void drawUpdateCounter(Gray4Canvas& canvas, const TtfText& font, unsigned updateIndex);

struct CounterBox {
  int x, y, w, h;
};
// Where drawUpdateCounter() draws (the dirty rectangle of one counter update).
CounterBox updateCounterBox(const Gray4Canvas& canvas);

}  // namespace bobo
