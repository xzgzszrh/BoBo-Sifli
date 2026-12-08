// SF-M4 part B spike: BoBo's language picker (Settings > Language) drawn by BoBo's own portable UI
// code on the SiFli panel (bobo-sifli/ui/language_screen.cpp). The shell owns the screen and input.
#pragma once

#include <cstdint>

#include "shell_gesture.h"

namespace bobo {
class Gray4Canvas;
namespace ui {
class DirtyList;
}
}  // namespace bobo

namespace bobo::uispike {

enum class Result : uint8_t { None, Redraw, Exit };

// Fonts (3 UI faces from BoBoSerifSC-Base.ttf + the CJK fallback) are created on the first call.
bool begin(Gray4Canvas* canvas, ui::DirtyList* dirty);
// Draws the whole screen into the canvas (the caller submits the dirty rectangles).
void render();
Result onGesture(const shell::Gesture& g);
// One-line timing / memory summary of the last render (console).
const char* lastReport();

}  // namespace bobo::uispike
