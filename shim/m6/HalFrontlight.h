// bobo-sifli: SiFli backend of lib/hal/HalFrontlight.h (same public surface; the shared header pulls in the ESP32
// FrontlightManager, so this one shadows it on the SiFli include path). SF-M6 had it inert ("no frontlight"); the
// gyd7n6 board does have one (SF-LIGHT 11-22): an AW99703 three-string LED driver on i2c1 (0x36), HWEN = PA53, a cool
// string (HVLED3, CLED-) and a warm string (HVLED2, WLED-) - SiFli-EPD-Platform boards/sf32lb57-epd-gyd7n6/
// bsp_frontlight.c. Implementation: app/hal_frontlight_sifli.cpp (console bobo_light).
#pragma once

#include <cstdint>

class HalFrontlight {
 public:
  static HalFrontlight& getInstance();

  void begin(uint8_t brightness, uint8_t warmth, bool on);

  bool present() const { return present_; }
  bool hasColorTemperature() const { return present_; }

  void setBrightness(uint8_t percent);
  void setWarmth(uint8_t warmPercent);
  void setOn(bool on);

  uint8_t brightness() const { return lastBrightness; }
  uint8_t warmth() const { return warmth_; }
  bool isOn() const { return lit; }

  // SiFli: the lock (T2) / power-off (T3) path turns the light off without touching the user's state (isOn() keeps
  // what the user chose); the wake path calls resume() with whether the light should come back.
  void suspend();
  void resume(bool on);
  bool suspended() const { return suspended_; }
  // SiFli 超省电模式: lit on the glass now (on, not suspended, fitted).
  bool lighting() const { return present_ && lit && !suspended_; }
  // After a DEEP sleep with the light on: true = the AW99703 kept its state (HWEN held); false = it was reset and has
  // just been lit again (app/hal_frontlight_sifli.cpp).
  bool checkChip();

 private:
  HalFrontlight() = default;
  void apply();

  uint8_t lastBrightness = 60;
  uint8_t warmth_ = 50;
  bool lit = false;
  bool present_ = false;
  bool suspended_ = false;
};

#define Frontlight HalFrontlight::getInstance()
