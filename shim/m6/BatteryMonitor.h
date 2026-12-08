// bobo-sifli (SF-PWR): the public surface of freeink-sdk libs/hardware/BatteryMonitor/BatteryMonitor.h for the
// shared code that names it (src/power/Power.cpp PWR:STAT). SiFli has no I2C gauge: the readings come from
// bobo::power::battery() (ADC + charger pins, hal/sifli/power_backend.cpp); implementation app/power_sifli.cpp.
#pragma once
#include <cstdint>

class BatteryMonitor {
 public:
  static constexpr int8_t PIN_NONE = -1;

  struct Status {
    bool supported = false;
    bool percentageKnown = false;
    bool millivoltsKnown = false;
    bool chargingKnown = false;
    bool externalPowerKnown = false;
    uint16_t percentage = 0;
    uint16_t millivolts = 0;
    bool charging = false;
    bool externalPower = false;
    int32_t pm1VinMv = -1;
    int32_t pm1VinOutMv = -1;
    int16_t pm1PowerSource = -1;
  };

  BatteryMonitor() = default;
  explicit BatteryMonitor(int8_t, float = 2.0f, int8_t = PIN_NONE) {}

  uint16_t readPercentage() const;
  bool readPercentageChecked(uint16_t& out) const;
  Status readStatus() const;
  uint16_t readMillivolts() const;
  double readVolts() const;
  bool readGaugeSample(uint16_t& millivolts, int16_t& milliamps) const;
  bool isCharging() const;
  bool isExternalPowerPresent(bool* known = nullptr) const;
  static uint16_t percentageFromMillivolts(uint16_t millivolts);
  static uint16_t percentageFromMillivolts(uint16_t millivolts, uint16_t previousPercent);
  static bool loadDesignCapacity() { return false; }
};
