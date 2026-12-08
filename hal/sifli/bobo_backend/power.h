// bobo-hal SiFli backend for <bobo/power.h> (feature/port 69731bd2 interface, blob 54032424; SF-PWR 2026-11-22).
// Implementation: hal/sifli/power_backend.cpp. Included at the end of <bobo/power.h>.
//
// Constraint(why, deepestAllowed): RAII, the system does not go below `deepestAllowed` while it lives.
//   T0_Active       rt_pm_request(PM_SLEEP_MODE_IDLE): WFI only (no LIGHT/DEEP), and the HCPU at full speed
//                   (240 MHz, PM_SCENARIO_UI) - what HalPowerManager::Lock means on ESP32.
//   T1_ReadingIdle  rt_pm_request(PM_SLEEP_MODE_LIGHT): LIGHT sleep allowed (RAM, peripherals and touch IRQ stay
//                   up), no DEEP; a lock (T2) waits for it.
//   T2_Locked       rt_pm_request(PM_SLEEP_MODE_DEEP): DEEP allowed, never STANDBY/hibernate (T3).
//   T3_Off          no request.
// The SDK's rt_pm selector only honours IDLE/NONE requests (pm.c _pm_enter_sleep); power_backend.cpp installs
// a select method (rt_pm_override_mode_select) that applies the tier policy - T1: LIGHT once the next timer is
// >= 2 ms away (the platform's board_pm.c normal_policy); T2 armed: DEEP from 30 ms (its sleep_policy) - and
// caps the result by the outstanding LIGHT/DEEP requests.
//
// SiFli extensions (NOT in the interface header yet - requested for
// the shared HAL, SF-PWR): setCpuLevel, enterTier/leaveTier, armRtcWake, resetReason, battery.
#pragma once

#include <cstddef>
#include <cstdint>

namespace bobo::power {

namespace sifli {
void hold(Tier deepestAllowed, const char* why);
void drop(Tier deepestAllowed, const char* why);
}  // namespace sifli

class Constraint {
 public:
  BOBO_INLINE explicit Constraint(const char* why, Tier deepestAllowed = Tier::T0_Active)
      : why_(why), tier_(deepestAllowed) {
    sifli::hold(tier_, why_);
  }
  BOBO_INLINE ~Constraint() { sifli::drop(tier_, why_); }
  Constraint(const Constraint&) = delete;
  Constraint& operator=(const Constraint&) = delete;
  Constraint(Constraint&&) = delete;
  Constraint& operator=(Constraint&&) = delete;
  const char* why() const { return why_; }
  Tier deepestAllowed() const { return tier_; }

 private:
  const char* why_;
  Tier tier_;
};

// ---- SiFli extensions -------------------------------------------------------------------------------------------
// 0 = lowest ... 3 = highest. 3 = PM_RUN_MODE_HIGH_SPEED (HCPU 240 MHz, PM_SCENARIO_UI held); 0-2 = the
// platform's idle level (PM_SCENARIO_UI released -> PM_RUN_MODE_MEDIUM_SPEED, applied by rt_pm at the next
// idle). Lowering is refused while a T0 constraint is held or the panel is busy (the run-mode switch re-clocks
// PSRAM and flash). Returns the level in effect.
uint8_t setCpuLevel(uint8_t level);
uint8_t cpuLevel();
uint32_t cpuHz();  // HCLK of the HCPU now

// T2: arm the locked policy (DEEP after 30 ms idle), touch IC to hibernate, battery sampling parked, HCPU to the
// idle level; returns at once (the caller's loop then waits for a wake event). leaveTier() undoes it.
// T3: hibernate (RAM lost); wakes on KEY1 (PA34, level) and on the RTC alarm if armRtcWake() was called.
// Does not return when it works (false = refused: key held, panel busy ...).
// T0/T1: leaveTier().
bool enterTier(Tier t);
void leaveTier();
Tier tier();

// RTC alarm `seconds` from now (<= 24 h): wakes DEEP (T2) and hibernate (T3). 0 cancels.
bool armRtcWake(uint32_t seconds);

// enum class ResetReason: in <bobo/power.h> since feature/port 26a2bb18 (SF-PWR request P1; the same enumerators).
ResetReason resetReason();
const char* resetReasonName(ResetReason r);
// What resetReason() was derived from (PMU boot mode, PMU wake/reset status at boot, the AON marker).
struct ResetInfo {
  uint8_t bootMode;   // pm_power_on_mode_t: PM_COLD_BOOT, PM_HIBERNATE_BOOT ...
  uint32_t pmuWsr;    // PMUC->WSR captured at boot (pm_get_pwron_wakeup_src)
  uint32_t marker;    // HPSYS_AON->RESERVE1 at boot (bobo-sifli software/panic marker)
};
ResetInfo resetInfo();
// Called right before a reboot the firmware chose (sys::restart, fault hooks): sets the AON marker.
void noteRestart(ResetReason why);

// struct Battery: in <bobo/power.h> since feature/port 26a2bb18 (P1; same fields). SiFli: mv 0 = no valid sample
// yet, pct -1 = unknown, charging = charger STAT (PA07) low while VBUS present, usb = VBUS detect (PA06).
Battery battery();

// ---- SiFli only (BoBo's SiFli entry, consoles, measurements) ----------------------------------------------------
namespace sifli {
// Installs the tier policy, the notify hook, the PA34 wake pin and the battery/charger worker. Before this the
// system never goes below IDLE. HalPowerManager::begin() calls it.
bool start();
bool started();
// This start came from a hibernate wake by the RTC alarm (else the key, when resetReason() == Wake).
bool wokeByRtc();
// Automatic LIGHT/DEEP on/off (off = IDLE only; console `bobo_pwr auto off`). Mode 0 off, 1 on, 2 on battery only\n// (default: on USB the T1 policy stays at IDLE so the CH343 console receives; a lock still goes DEEP).
void setAuto(bool on);
bool autoOn();
void setAutoMode(uint8_t mode);
uint8_t autoMode();
// The console keeps the system out of LIGHT/DEEP for `ms` after each received byte (default 30 s).
void setConsoleHold(uint32_t ms);
uint32_t consoleHold();
// The console hold off for `seconds` (0 = back on now): a measurement with the host attached.
void quietFor(uint32_t seconds);
uint16_t count(Tier t);
// rt_tick of the last wake whose HPAON WSR had the KEY1 pin bit (0 = none yet).
uint32_t lastKeyWakeTick();
// Sample the battery now (worker thread).
void kickBattery();
// 超省电模式 (SETTINGS.powerSaver; app/power_sifli.cpp): the reading tier T1 sleeps DEEP between page turns (T2's
// policy, RAM and the screen kept) - woken by the key line (PA34) and the touch IRQ (PA02, armed as an HPAON wake pin
// when the SoC allows it; otherwise LIGHT, unless `bobo_pwr saver keysonly on`). The battery is sampled every minute.
// saverLight(): the front light is lit (DEEP keeps it: PA53 is held; saverLightLost() after a failed check stops DEEP
// while it is lit). Console: bobo_pwr saver.
void setSaver(bool on);
bool saverOn();
void saverLight(bool lit);
void saverLightLost();
bool saverDeepNow();
uint32_t touchWakes();
// PA02 is no HPAON wake pin on the SF32LB57: whether its GPIO1 interrupt wakes DEEP is probed on the board -
// noteTouchDown() (hal/sifli/input.cpp, first DOWN of a contact) right after a DEEP exit tells. Until it is known
// (saverProbing()), the UI loop wakes at least every 2 s so a missed tap waits little.
bool saverProbing();
void noteTouchDown();
struct Residency {
  uint32_t sinceMs;
  uint32_t idleCount, lightCount, deepCount;
  uint32_t lightMs, deepMs;
  uint32_t wKey, wRtc, wLptim, wGpio, wOther;
};
Residency residency();
void resetResidency();
void printStat();
void batteryBurst(int n, int gapMs);
}  // namespace sifli

}  // namespace bobo::power
