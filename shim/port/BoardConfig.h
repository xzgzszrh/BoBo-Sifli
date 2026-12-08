// bobo-sifli shim (SF-M5, SF-M6): the part of BoBo's BoardConfig (freeink-sdk libs/hardware/BoardConfig, ESP32:
// Arduino, driver/gpio.h, the Metalio board classes) that the shared UI sources read, with the SiFli SF32LB57
// EPD board's values (E0470A03, 1216 x 684 native = the 4.7" Metalio E-Ink 4 Plus geometry, FT5446 touch, no
// frontlight / haptics / IMU). The build defines FREEINK_DEVICE_METALIO_EINK4PLUS=1 for the UI density (icon
// sets, components/UiDensity.h) - the same panel resolution - but this is not that board.
// isMetalioEInk4Plus() is nevertheless true since the 632e2566 snapshot switch: it is
// how MappedInputManager::reservedAiKey() names BTN_CONFIRM as the reserved AI key and ActivityManager's AI-key
// router (hold = voice capsule; KEY2 held, <bobo/input_frame.h> boardKeyMapSifliGyd7n6) runs. Its other readers in
// the snapshot: Home drawn clean after leaving a book (the 4.7" Plus behaviour, the same AA reader) and the
// background-playback-keys setting. isMetalioEInk4() stays false (UvcCamera, the S3 expander). A capability
// (e.g. Caps::aiKey) instead of the board name is a HAL request (SF-NET).
#pragma once

#include <cstdint>

#ifndef FREEINK_CAP_TOUCH
#define FREEINK_CAP_TOUCH 1
#endif
#ifndef FREEINK_CAP_FRONTLIGHT
#define FREEINK_CAP_FRONTLIGHT 0
#endif
#ifndef FREEINK_CAP_WARMLIGHT
#define FREEINK_CAP_WARMLIGHT 0
#endif
#ifndef FREEINK_CAP_HAPTIC
#define FREEINK_CAP_HAPTIC 0
#endif
#ifndef FREEINK_CAP_USB_MSC
#define FREEINK_CAP_USB_MSC 0
#endif

namespace BoardConfig {

enum class DisplayController : uint8_t { SSD1677, UC8253, ED2208, LgfxEpd, IT8951, UC8279, UC8179, UC8279C, Epdiy, E0470A03 };
enum class TouchController : uint8_t { None, Chsc6x, Gt911, Ft5x06, Ft6336u, Gslx680, Cst816, Ft5446 };

struct ViewableInsets {
  uint8_t top = 0, right = 0, bottom = 0, left = 0;
};

struct TouchConfig {
  TouchController controller = TouchController::Ft5446;
  bool hasHomeKey = false;
};

struct Board {
  const char* name = "SiFli SF32LB57 EPD (gyd7n6)";
  DisplayController displayController = DisplayController::E0470A03;
  uint16_t displayWidth = 1216;
  uint16_t displayHeight = 684;
  TouchConfig touch{};
  ViewableInsets viewableInsets{};
};

inline constexpr Board ACTIVE{};

inline constexpr bool hasTouch() { return true; }
inline constexpr bool hasHomeKey() { return false; }
inline constexpr bool isMetalioEInk4() { return false; }
inline constexpr bool isMetalioEInk4Plus() { return true; }  // see the top: the reserved AI key (KEY2 held)
inline void holdPowerRails() {}

}  // namespace BoardConfig
