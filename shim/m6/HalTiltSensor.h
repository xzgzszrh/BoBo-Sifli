// bobo-sifli (SF-M6): SiFli backend of lib/hal/HalTiltSensor.h (same public surface). The gyd7n6 board has no
// IMU: isAvailable() is false, no gesture ever fires (what ESP32 boards without an IMU see).
#pragma once

#include <cstdint>

namespace CrossPointOrientation {
enum Value : uint8_t { PORTRAIT = 0, LANDSCAPE_CW = 1, INVERTED = 2, LANDSCAPE_CCW = 3 };
}

namespace CrossPointTiltPageTurn {
enum Value : uint8_t { TILT_OFF = 0, TILT_NORMAL = 1, TILT_INVERTED = 2 };
}

class HalTiltSensor;
extern HalTiltSensor halTiltSensor;

class HalTiltSensor {
 public:
  void begin() {}
  bool wake() { return false; }
  bool deepSleep() { return true; }
  bool isAvailable() const { return false; }
  void update(const uint8_t, const uint8_t, const bool) {}
  bool wasTiltedForward() { return false; }
  bool wasTiltedBack() { return false; }
  bool hadActivity() { return false; }
  void clearPendingEvents() {}
  void suppressFor(unsigned long) {}
};
