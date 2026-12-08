// bobo-sifli (SF-M6, SF-PWR): SiFli backend of lib/hal/HalPowerManager.h (same public surface; implementation in
// app/power_sifli.cpp). Battery: bobo::power::battery() (ADC "bat1" channel 11, VBUS PA06, charger STAT PA07).
// Lock = one bobo::power::Constraint at T0 (rt_pm IDLE request + full HCPU speed) - what the Lock is on ESP32
// (feature/port's bobo/power.h: Constraint == HalPowerManager::Lock there). setPowerSaving() is accepted (the
// SiFli idle level comes from rt_pm sleep, not from a lower clock); startDeepSleep() is the SiFli lock / power-off
// (app/power_sifli.cpp: T2 with RAM kept, or T3 hibernate).
#pragma once

#include <bobo/input.h>
#include <bobo/os.h>
#include <bobo/power.h>

#include <cstdint>

class HalPowerManager;
extern HalPowerManager powerManager;

class HalPowerManager {
 public:
  static constexpr int LOW_POWER_FREQ = 80;
  static constexpr unsigned long IDLE_POWER_SAVING_MS = 3000;
  static constexpr unsigned long BATTERY_POLL_MS = 1000;

  void begin();
  void update();
  void setPowerSaving(bool enabled);
  enum class Shutdown : uint8_t { Lock = 1, Timeout = 2, Off = 3 };
  void startDeepSleep(bobo::input::Device& gpio, Shutdown kind = Shutdown::Lock);
  void setTestWake(uint8_t seconds) { testWakeSeconds = seconds; }
  uint16_t getBatteryPercentage() const;
  bool isCharging() const;
  uint16_t batteryMillivolts() const;
  int16_t batteryCurrentMa() const;
  int16_t batteryAverageMa() const;
  static const char* resetReason();

  class Lock {
   public:
    explicit Lock() : c_("HalPowerManager::Lock", bobo::power::Tier::T0_Active) {}
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;
    Lock(Lock&&) = delete;
    Lock& operator=(Lock&&) = delete;

   private:
    bobo::power::Constraint c_;
  };

  uint8_t testWakeSeconds = 0;

 private:
  bool lowPower = false;
};
