// bobo-sifli dev shell (SiFli-only): the gestures its own Gray4 screens (light-app launcher, language page,
// Lua apps) react to, derived from bobo::input events (port/step5-input interface; SF-M6). The interface's
// event layer already classifies keys (Short on the press edge unless a long press is bound: KeyPolicy) and
// touch (Tap / LongPress / Swipe); this only renames them for the shell and maps touch from the panel-native
// frame (1216 x 684) to the portrait Gray4 screens (684 x 1216). BoBo's own screens do not use this: they read
// the frame layer through MappedInputManager.
#pragma once

#include <bobo/input.h>

#include <cstdint>

namespace bobo::shell {

enum class Key : uint8_t { None, Power, Up, Down };

struct Gesture {
  enum class Type : uint8_t { None, Tap, LongTap, Swipe, KeyPress, KeyLong, Back };
  Type type = Type::None;
  int x = 0, y = 0;    // portrait: tap point / swipe start
  int dx = 0, dy = 0;  // swipe direction -1/0/1
  Key key = Key::None;
  uint32_t durationMs = 0;
};

inline const char* keyName(Key k) {
  switch (k) {
    case Key::Power:
      return "power";
    case Key::Up:
      return "up";
    case Key::Down:
      return "down";
    default:
      return "none";
  }
}

inline constexpr int kPortraitW = 684;  // LCD_HOR_RES_MAX

// Panel-native touch point -> portrait screen point (display.cpp's frame mapping, inverted).
inline void toPortrait(int nx, int ny, int& px, int& py) {
  px = kPortraitW - 1 - ny;
  py = nx;
}

// An event poll() returned -> a shell gesture (false: nothing for the shell, e.g. raw Press/Down/Up).
inline bool toGesture(const input::Event& e, Gesture& g) {
  g = Gesture{};
  if (e.kind == input::Kind::Key && (e.action == input::Action::Short || e.action == input::Action::Long)) {
    g.type = e.action == input::Action::Short ? Gesture::Type::KeyPress : Gesture::Type::KeyLong;
    g.key = e.code == input::BTN_POWER ? Key::Power : e.code == input::BTN_UP ? Key::Up : Key::Down;
    g.durationMs = e.durationMs;
    return true;
  }
  if (e.kind != input::Kind::Touch) return false;
  if (e.action != input::Action::Tap && e.action != input::Action::LongPress && e.action != input::Action::Swipe)
    return false;
  toPortrait(e.x, e.y, g.x, g.y);
  g.durationMs = e.durationMs;
  if (e.action == input::Action::Tap) {
    g.type = Gesture::Type::Tap;
  } else if (e.action == input::Action::LongPress) {
    g.type = Gesture::Type::LongTap;
  } else {
    int ex, ey;
    toPortrait(e.x2, e.y2, ex, ey);
    const int dx = ex - g.x, dy = ey - g.y;
    if ((dx < 0 ? -dx : dx) >= (dy < 0 ? -dy : dy))
      g.dx = dx > 0 ? 1 : -1;
    else
      g.dy = dy > 0 ? 1 : -1;
    // A right swipe from the left 5 % of the screen is Back (as before).
    g.type = (g.dx > 0 && g.x < kPortraitW / 20) ? Gesture::Type::Back : Gesture::Type::Swipe;
  }
  return true;
}

}  // namespace bobo::shell
