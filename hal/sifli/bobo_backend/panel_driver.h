// bobo-hal SiFli backend for <bobo/panel_driver.h> (feature/port fb83b0c9 interface; SF-M6).
// HalDisplay (lib/hal/HalDisplay.h, portable since fb83b0c9) holds a PanelDriver by value; on SiFli the panel
// is the bobo::display backend itself (hal/sifli/display.cpp: E0470A03 driver, LCDC + TCON), so the driver
// object carries no state. SiFli's HalDisplay member functions: hal/sifli/hal_display.cpp.
// Native frame: 1216 x 684, the E0470A03 scan layout (= the Mono1 frame, GfxRenderer Portrait upright).
#pragma once

#include <cstdint>

namespace bobo::display {

struct PanelDriver {};

// The names portable code compares against (SSD1677, UC8279) plus this board's controller.
enum class Controller : uint8_t { SSD1677, UC8279, E0470A03 };

inline constexpr uint16_t kPanelWidth = 1216;
inline constexpr uint16_t kPanelHeight = 684;

// feature/port 897f43f7: pixels of the native portrait frame under the bezel. The gyd7n6 board shows the whole
// panel (the platform's UI draws to every edge; shim/port/BoardConfig.h used zeros since SF-M5).
struct ViewableInsets {
  uint8_t top, right, bottom, left;
};
BOBO_INLINE const ViewableInsets& viewableInsets() {
  static constexpr ViewableInsets kInsets{0, 0, 0, 0};
  return kInsets;
}

}  // namespace bobo::display
