// bobo-hal SiFli backend for <bobo/power.h> + the SiFli power extensions (bobo_backend/power.h). SF-PWR 2026-11-22.
//
// Sleep: rt_pm (SDK middleware/system/bf0_pm.c + rtos/.../drivers/pm/pm.c) with PM_DEEP_ENABLE. Until start() the
// policy below keeps the system in IDLE (WFI only), as the platform does before board_pm_init. start() (from
// HalPowerManager::begin, once BoBo runs) installs:
//   - a mode-select method: T1 (normal) LIGHT once the next timer is >= 2 ms away; T2 (locked) DEEP from 30 ms,
//     else LIGHT; capped by LIGHT/DEEP requests (Constraint T1/T2); IDLE while the console received a byte in
//     the last `hold` ms (LIGHT loses the UART bytes that follow the waking one, docs troubleshooting P-series)
//     or with auto sleep off. IDLE/NONE requests (Constraint T0, drivers, the EPD power-on) are honoured by
//     rt_pm itself before the select method is asked.
//   - a notify hook: residency per mode (GTIMER), wake sources (HPAON WSR at exit, before the GPIO handler clears
//     the PIN bits), and after DEEP the LCDC resume flag of the panel driver (epd_panel_resume, as board_pm.c).
//   - PA34 (KEY1; the three keys share it, buttons.c) as the HPAON wake pin, rising edge.
// Battery: the platform's battery_epd.c / bsp_epd_charge.c behaviour without its service thread: ADC "bat1"
// channel 11 (0.1 mV units), VBUS detect PA06 (high = present), charger STAT PA07 (low = charging); percentage
// from the SDK reference curves (customer/boards/sf32lb52-nano_base/battery_table.c, the ones the platform
// links) with a 35/65 smoothing and a 1 %-per-sample, direction-checked step (battery_calculator.c's rules).
// Reset reason: PMU boot mode + PMUC WSR at boot (rt_application_init_power_on_mode) + a marker in retained PSRAM
// written by noteRestart() before a chosen reboot (a SYSRSTREQ without a marker counts as Software).
#include <bobo/input.h>
#include <bobo/log.h>
#include <bobo/os.h>
#include <bobo/power.h>
#include <finsh.h>
#include <rtdevice.h>
#include <rthw.h>
#include <rtthread.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "adc_share.h"
#include "board.h"
#include "drv_gpio.h"
#include "drv_io.h"  // battery_lookup_point_t + the reference curve tables (SDK customer/boards/include)
#include "mem_section.h"
extern "C" {
#include "bf0_pm.h"
}

extern "C" {
// Panel driver (third_party/sifli-epd-platform, reference57/epd_e0470a03.c).
void epd_panel_resume(void);
bool epd_panel_idle(void);
// Board (SiFli-EPD-Platform boards/sf32lb57-epd-gyd7n6: bsp_touch_ft5446.c, bsp_lcd_tp.c).
rt_err_t bsp_touch_set_sleep(bool sleeping);
rt_err_t bsp_touch_power_hold_begin(void);
rt_err_t bsp_touch_power_hold_end(void);
void BSP_TP_PowerDown(void);
void BSP_TP_PowerUp(void);
}

// Reset marker: two words in retained PSRAM .bss (not in the zero table, so a warm reset - SYSRSTREQ, IWDT - leaves
// it; a power loss leaves garbage, which the complement check rejects). HPSYS_AON RESERVE1 was tried first: a
// SYSRSTREQ clears it (v606: soft and panic reboots both read 0). The D-cache is write-back over PSRAM: cleaned after
// the write, invalidated before the read.
L2_RET_BSS_SECT_BEGIN(bobo_reset_marker)
ALIGN(32) static volatile uint32_t g_resetMarker[8] L2_RET_BSS_SECT(bobo_reset_marker);
L2_RET_BSS_SECT_END

// Boot-safe policy until start() (the platform keeps the same one, board_pm.c): never deeper than IDLE.
extern "C" const pm_policy_t pm_policy[] = {{30, PM_SLEEP_MODE_IDLE}};

namespace bobo::power {
namespace sifli {
namespace {

constexpr const char* kTag = "power";
constexpr uint32_t kMarkerMagic = 0xB0B0A000u;  // | ResetReason in the low byte
constexpr int kUsbPin = 6, kChgPin = 7;          // bsp_epd_charge.c
constexpr int kBatChannel = 11;                  // battery_epd.c
constexpr uint32_t kBatPeriodMs = 10000;         // battery_epd.c BATTERY_VOLTAGE_PERIOD_MS

// ---- constraints ------------------------------------------------------------------------------------------------
volatile uint16_t g_count[4];
struct Holder {
  const char* why;
  uint8_t tier;
  uint16_t n;
};
Holder g_holders[24];
uint32_t g_holderOverflow = 0;

uint8_t pmModeFor(Tier t) {
  switch (t) {
    case Tier::T0_Active:
      return PM_SLEEP_MODE_IDLE;
    case Tier::T1_ReadingIdle:
      return PM_SLEEP_MODE_LIGHT;
    case Tier::T2_Locked:
      return PM_SLEEP_MODE_DEEP;
    default:
      return PM_SLEEP_MODE_MAX;
  }
}

// ---- state -------------------------------------------------------------------------------------------------------
bool g_started = false;
// Automatic LIGHT/DEEP: 0 off, 1 on, 2 on battery only (default: on USB - the CH343 console shares the USB-C - T1 stays
// in IDLE so the console receives; a lock still goes DEEP). bobo_pwr auto on|off|battery.
volatile uint8_t g_autoMode = 2;
volatile bool g_locked = false;      // T2 armed
volatile bool g_lockCpuLow = true;   // T2 drops the HCPU to the idle level (as the platform's system sleep)
volatile Tier g_tier = Tier::T0_Active;
volatile rt_tick_t g_consoleRx = 0;
volatile uint32_t g_holdMs = 120000;  // console keep-awake after a received byte (bobo_pwr hold)
rt_err_t (*g_prevRxInd)(rt_device_t, rt_size_t) = nullptr;
uint32_t g_keyMask = 0;
int8_t g_keyPin = -1;
uint8_t g_cpuLevel = 3;
bool g_uiScenario = false;
bool g_rtcArmed = false;

// ---- 超省电模式 (SETTINGS.powerSaver; app/power_sifli.cpp calls setSaver) -------------------------------------------
// The reading tier (T1) sleeps DEEP between page turns instead of LIGHT: RAM, the page on the glass and the front light
// stay as they are (the AW99703 keeps its brightness while HWEN = PA53 is high, and DEEP isolates the PA pads with
// their levels: bf0_pm.c HAL_HPAON_DISABLE_PAD, no board IO power-down on gyd7n6). Woken by the key line (PA34, all
// three keys) and the touch IRQ (FT5446 INT, PA02, falling) when it is an HPAON wake pin. The official platform only
// goes DEEP after its wallpaper sleep (board_pm.c sleep_policy, front light off): this is the same DEEP policy with
// the screen in front kept and the touch IC left scanning.
volatile bool g_saver = false;
volatile bool g_saverDeep = true;     // bobo_pwr saver deep on|off (off: the saver sleeps LIGHT like T1)
volatile bool g_saverDeepLit = true;  // DEEP while the front light is lit (off after a failed light check)
volatile bool g_saverLit = false;     // the front light is lit (app/power_sifli.cpp, every loop pass)
volatile bool g_saverKeysOnly = false;  // bobo_pwr saver keysonly: DEEP without a touch wake (taps wait for a key)
// PA02 is no HPAON wake pin on the SF32LB57 (bf0_hal_hpaon_sf32lb57x.c: PA24-27, PA33-42 only), but the SDK's DEEP keeps
// HPAON_WAKEUP_SRC_GPIO1 enabled (bf0_pm.c), which the touch IRQ's GPIO1 interrupt may raise - unverified on this board.
// So the saver probes it: DEEP is allowed, and each touch-down right after a DEEP exit tells (noteTouchDown):
//   1  woken by GPIO1 -> the touch wakes DEEP, keep it;
//  -1  twice the contact only arrived with an unrelated wake (its IRQ waited, pending) -> LIGHT from then on;
//   0  not known yet (the UI loop wakes every 2 s meanwhile, app/power_sifli.cpp, so a missed tap waits <= 2 s once).
volatile int8_t g_gpioWake = 0;
uint8_t g_gpioMisses = 0;
uint32_t g_gpioHits = 0;
int8_t g_touchPin = -2;               // PA02's HPAON wake pin; -1: none (keys only), -2: not asked yet
bool g_touchArmed = false;
uint32_t g_touchMask = 0;
uint32_t g_wTouch = 0;
constexpr uint32_t kSaverBatPeriodMs = 60000;  // battery voltage every minute in the saver (else every 10 s)

// ---- residency (GTIMER ticks) ------------------------------------------------------------------------------------
struct ModeStat {
  uint32_t count;
  uint64_t gt;
};
ModeStat g_stat[PM_SLEEP_MODE_MAX];
uint32_t g_enterGt = 0;
uint32_t g_statSinceGt = 0;
rt_tick_t g_statSinceTick = 0;
uint32_t g_wKey = 0, g_wRtc = 0, g_wLptim = 0, g_wGpio = 0, g_wOther = 0;
volatile uint32_t g_lastWsr = 0;
volatile rt_tick_t g_lastKeyWakeTick = 0;
volatile uint32_t g_lastKeyWakeGt = 0;
volatile uint32_t g_lastExitGt = 0;
volatile uint8_t g_lastMode = 0;

// ---- reset reason ------------------------------------------------------------------------------------------------
ResetInfo g_reset{};
ResetReason g_reason = ResetReason::PowerOn;

// ---- battery -----------------------------------------------------------------------------------------------------
struct rt_semaphore g_batSem;
volatile bool g_batParked = false;
volatile bool g_batKick = false;
volatile bool g_touchResume = false;
volatile Battery g_bat{0, -1, false, false};
uint32_t g_batFiltered = 0;  // 0.1 mV
rt_device_t g_adc = nullptr;
uint32_t g_batSamples = 0, g_batErrors = 0;
uint32_t g_lastRawTenthMv = 0;
rt_tick_t g_lastSampleTick = 0;
bool g_usbIrq = false;

float gtFreq() {
  const float f = HAL_LPTIM_GetFreq();
  return f > 1000.0f ? f : 32768.0f;
}
uint32_t gtToMs(uint64_t gt) { return static_cast<uint32_t>(static_cast<double>(gt) * 1000.0 / gtFreq()); }

// The console's software RX ring (serial framework, DMA RX: put_index moves in the UART idle-line interrupt). A
// move = bytes arrived; this does not depend on the rx_indicate hook (finsh installs its own when its thread starts,
// which can be after start(): consoleRxInd is put back by ensureConsoleHook(), this check covers the gap).
rt_device_t g_console = nullptr;
volatile uint16_t g_lastPut = 0;
volatile uint32_t g_rxInd = 0, g_rxSeen = 0, g_hookFixes = 0;

void noteConsoleRx() {
  if (!g_console) return;
  const auto* serial = reinterpret_cast<const struct rt_serial_device*>(g_console);
  const auto* fifo = static_cast<const struct rt_serial_rx_fifo*>(serial->serial_rx);
  if (!fifo) return;
  const uint16_t put = fifo->put_index;
  if (put != g_lastPut) {
    g_lastPut = put;
    g_consoleRx = rt_tick_get() | 1u;
    ++g_rxSeen;
  }
}

volatile rt_tick_t g_quietUntil = 0;  // bobo_pwr quiet <s>: the console hold is off until then (measurements)

bool consoleActive() {
  noteConsoleRx();
  if (g_quietUntil && static_cast<int32_t>(g_quietUntil - rt_tick_get()) > 0) return false;
  const uint32_t hold = g_holdMs;
  return hold && g_consoleRx && (rt_tick_get() - g_consoleRx) < rt_tick_from_millisecond(hold);
}

volatile uint32_t g_selHeld = 0, g_selSleepRecentRx = 0;

// rt_pm select method (interrupts off, idle thread).
uint8_t selectMode(rt_tick_t tick) {
  if (!g_autoMode) return PM_SLEEP_MODE_IDLE;
  if (consoleActive()) {
    ++g_selHeld;
    return PM_SLEEP_MODE_IDLE;
  }
  if (g_autoMode == 2 && !g_locked && g_bat.usb) return PM_SLEEP_MODE_IDLE;  // T1 on battery only
  if (g_consoleRx && rt_tick_get() - g_consoleRx < rt_tick_from_millisecond(1000)) ++g_selSleepRecentRx;
  uint8_t mode = PM_SLEEP_MODE_IDLE;
  // 超省电模式: T1 takes T2's DEEP policy (30 ms) while nothing that DEEP would cut is in use: a touch wake source
  // (or no touch IC), the light either off or allowed across DEEP. The EPD refresh, Wi-Fi and T0 holders cap it
  // below (their IDLE/LIGHT requests), as for the lock.
  const bool saverDeep = g_saver && g_saverDeep &&
                         (g_touchArmed || (g_touchPin == -1 && (g_saverKeysOnly || g_gpioWake >= 0))) &&
                         (!g_saverLit || g_saverDeepLit);
  if ((g_locked || saverDeep) && tick >= rt_tick_from_millisecond(30))
    mode = PM_SLEEP_MODE_DEEP;
  else if (tick >= rt_tick_from_millisecond(2))
    mode = PM_SLEEP_MODE_LIGHT;
  if (mode > PM_SLEEP_MODE_LIGHT && rt_pm_sleep_mode_state_get(PM_SLEEP_MODE_LIGHT)) mode = PM_SLEEP_MODE_LIGHT;
  if (mode > PM_SLEEP_MODE_DEEP && rt_pm_sleep_mode_state_get(PM_SLEEP_MODE_DEEP)) mode = PM_SLEEP_MODE_DEEP;
  return mode;
}

void pmNotify(uint8_t event, uint8_t mode, void*) {
  if (event == RT_PM_ENTER_SLEEP) {
    g_enterGt = HAL_GTIMER_READ();
    return;
  }
  const uint32_t now = HAL_GTIMER_READ();
  if (mode < PM_SLEEP_MODE_MAX) {
    ++g_stat[mode].count;
    g_stat[mode].gt += now - g_enterGt;
  }
  const uint32_t wsr = HAL_HPAON_GET_WSR();
  g_lastWsr = wsr;
  g_lastExitGt = now;
  g_lastMode = mode;
  if (wsr & g_keyMask) {
    ++g_wKey;
    g_lastKeyWakeTick = rt_tick_get();
    g_lastKeyWakeGt = now;
    input::sifli::kickKeys();  // SF-INPUT: the key decoder looks at the line even if its edge was missed
  } else if (g_touchMask && (wsr & g_touchMask)) {
    ++g_wTouch;  // 超省电模式: the FT5446 INT woke DEEP (its GPIO interrupt follows and reads the contact)
  } else if (wsr & HPSYS_AON_WSR_RTC) {
    ++g_wRtc;
  } else if (wsr & HPSYS_AON_WSR_LPTIM1) {
    ++g_wLptim;
  } else if (wsr & HPSYS_AON_WSR_GPIO1) {
    ++g_wGpio;
  } else {
    ++g_wOther;
  }
  // SDK DEEP stops the LCDC clocks without RTGRAPHIC CTRL_RESUME: the panel driver restores the TCON at its next
  // power-on (board_pm.c does the same).
  if (mode == PM_SLEEP_MODE_DEEP) epd_panel_resume();
}

// Console spinner: on this board console lines arrive cut to their first byte while the HCPU sits in WFI (rt_pm
// IDLE) or LIGHT between bursts (measured: 20 of 20 lines lost with automatic sleep off; BoBo images without
// RT_USING_PM never executed WFI in the idle thread). While the console is in use (a byte within `hold`) a thread
// just above the idle thread keeps the CPU out of WFI, so the UART RX DMA always has its clocks. Woken from the
// RX indication; no periodic wake when the console is quiet.
struct rt_semaphore g_spinSem;
bool g_spinReady = false;
volatile bool g_spinEnabled = true;
volatile uint32_t g_spinRuns = 0;

rt_err_t consoleRxInd(rt_device_t dev, rt_size_t size) {
  g_consoleRx = rt_tick_get() | 1u;
  ++g_rxInd;
  if (g_spinReady) rt_sem_release(&g_spinSem);
  return g_prevRxInd ? g_prevRxInd(dev, size) : RT_EOK;
}

void spinThread(void*) {
  for (;;) {
    rt_sem_take(&g_spinSem, RT_WAITING_FOREVER);
    ++g_spinRuns;
    for (;;) {
      rt_base_t level = rt_hw_interrupt_disable();
      const bool active = g_spinEnabled && consoleActive();
      rt_hw_interrupt_enable(level);
      if (!active) break;
      for (volatile int i = 0; i < 5000; ++i) {
      }
    }
    // Drain releases that came while spinning: the next take waits for a new byte.
    while (rt_sem_trytake(&g_spinSem) == RT_EOK) {
    }
  }
}

// finsh sets its own rx_indicate when its thread first runs (shell.c finsh_set_device), possibly after start():
// chain ours in front again whenever it is not the installed one.
void ensureConsoleHook() {
  if (!g_console) return;
  const rt_base_t level = rt_hw_interrupt_disable();
  if (g_console->rx_indicate != consoleRxInd) {
    g_prevRxInd = g_console->rx_indicate;
    g_console->rx_indicate = consoleRxInd;
    ++g_hookFixes;
  }
  rt_hw_interrupt_enable(level);
}

void holderAdd(const char* why, Tier t, int delta) {
  const uint8_t ti = static_cast<uint8_t>(t);
  for (auto& h : g_holders) {
    if (h.why == why && h.tier == ti && h.n) {
      h.n = static_cast<uint16_t>(h.n + delta);
      return;
    }
  }
  if (delta < 0) return;
  for (auto& h : g_holders) {
    if (!h.n) {
      h = Holder{why, ti, 1};
      return;
    }
  }
  ++g_holderOverflow;
}

bool keyPressed() { return rt_pin_read(BSP_KEY1_PIN) != 0; }  // BSP_KEY1_ACTIVE_HIGH

// ---- run mode ----------------------------------------------------------------------------------------------------
void uiScenario(bool on) {
  if (g_uiScenario == on) return;
  if (on)
    pm_scenario_start(PM_SCENARIO_UI);
  else
    pm_scenario_stop(PM_SCENARIO_UI);
  g_uiScenario = on;
}

// Level < 3: 2 = NORMAL (144 MHz), 1 = MEDIUM (48 MHz, the platform's system-sleep level), 0 = LOW. A lower run
// mode is applied by rt_pm at the next idle (pm.c _pm_frequency_scaling), not under the SD lock: only for quiet
// moments (T2, console tests). Level 3: HIGH (240 MHz) at once, pm_scenario_start holds the SD lock meanwhile.
void applyLevel(uint8_t level) {
  if (level >= 3) {
    uiScenario(true);
    return;
  }
  static const uint8_t kMode[3] = {PM_RUN_MODE_LOW_SPEED, PM_RUN_MODE_MEDIUM_SPEED, PM_RUN_MODE_NORMAL_SPEED};
  uiScenario(false);  // -> MEDIUM (+ the scenario's deep-WFI divider)
  rt_pm_run_enter(kMode[level]);
}

// ---- reset reason ------------------------------------------------------------------------------------------------
void captureReset() {
  g_reset.bootMode = static_cast<uint8_t>(SystemPowerOnModeGet());
  g_reset.pmuWsr = pm_get_pwron_wakeup_src();
  SCB_InvalidateDCache_by_Addr(const_cast<uint32_t*>(g_resetMarker), sizeof(g_resetMarker));
  g_reset.marker = g_resetMarker[0] == ~g_resetMarker[1] ? g_resetMarker[0] : 0;
  g_resetMarker[0] = g_resetMarker[1] = 0;
  SCB_CleanDCache_by_Addr(const_cast<uint32_t*>(g_resetMarker), sizeof(g_resetMarker));
  const uint32_t m = g_reset.marker;
  const bool marked = (m & 0xFFFFFF00u) == kMarkerMagic;
  if (g_reset.bootMode == PM_HIBERNATE_BOOT || g_reset.bootMode == PM_SHUTDOWN_BOOT)
    g_reason = ResetReason::Wake;
  else if (g_reset.pmuWsr & PMUC_WSR_IWDTRST)
    g_reason = ResetReason::Watchdog;
  else if (marked && (m & 0xFF) == static_cast<uint8_t>(ResetReason::Panic))
    g_reason = ResetReason::Panic;
  else if (marked && (m & 0xFF) == static_cast<uint8_t>(ResetReason::Watchdog))
    g_reason = ResetReason::Watchdog;
  else if (marked || g_reset.bootMode == PM_REBOOT_BOOT || (g_reset.pmuWsr & PMUC_WSR_SYSRSTREQ))
    g_reason = ResetReason::Software;  // a system reset request without a Panic marker
  else if (g_reset.pmuWsr & PMUC_WSR_LOWBAT)
    g_reason = ResetReason::Brownout;
  else
    g_reason = ResetReason::PowerOn;
}

// ---- battery -----------------------------------------------------------------------------------------------------
// battery_calculator.c battery_percent_from_curve_table(): tables descend from 100 %, voltages in 0.1 mV.
int percentFromCurve(const battery_lookup_point_t* t, uint32_t n, uint32_t tenthMv) {
  if (!n) return -1;
  if (tenthMv >= t[0].voltage) return t[0].percent;
  for (uint32_t i = 1; i < n; ++i) {
    if (tenthMv > t[i].voltage) {
      const auto& hi = t[i - 1];
      const auto& lo = t[i];
      return lo.percent + static_cast<int>((hi.percent - lo.percent) * (tenthMv - lo.voltage) / (hi.voltage - lo.voltage));
    }
  }
  return t[n - 1].percent;
}

void readPins(bool& usb, bool& charging) {
  usb = rt_pin_read(kUsbPin) == PIN_HIGH;
  charging = usb && rt_pin_read(kChgPin) == PIN_LOW;
}

bool sampleVoltage(uint32_t& tenthMv) {
  if (!g_adc) {
    g_adc = rt_device_find("bat1");
    if (g_adc && rt_device_open(g_adc, RT_DEVICE_OFLAG_RDONLY) != RT_EOK) g_adc = nullptr;
  }
  rt_uint32_t v = 0;
  bobo::sifli::AdcGuard adc;  // SF-INPUT: not while the key line is being read (hal/sifli/adc_share.h)
  if (!g_adc || rt_device_read(g_adc, kBatChannel, &v, sizeof(v)) != sizeof(v)) {
    ++g_batErrors;
    return false;
  }
  tenthMv = v;
  return true;
}

void publishBattery(bool sampleV) {
  Battery b;
  b.mv = g_bat.mv;
  b.pct = g_bat.pct;
  bool usb = false, chg = false;
  readPins(usb, chg);
  const bool usbChanged = usb != g_bat.usb;
  const bool stateChanged = chg != g_bat.charging;
  b.usb = usb;
  b.charging = chg;
  uint32_t raw = 0;
  if (sampleV && sampleVoltage(raw)) {
    ++g_batSamples;
    g_lastRawTenthMv = raw;
    g_lastSampleTick = rt_tick_get();
    // battery_epd.c configuration of the SDK calculator: weights 35/65 per sample.
    g_batFiltered = (!g_batFiltered || stateChanged) ? raw : (g_batFiltered * 35u + raw * 65u) / 100u;
    b.mv = static_cast<uint16_t>(g_batFiltered / 10u);
    int pct = chg ? percentFromCurve(charging_curve_table, charging_curve_table_size, g_batFiltered)
                  : percentFromCurve(discharge_curve_table, discharge_curve_table_size, g_batFiltered);
    const int last = g_bat.pct;
    if (last >= 0 && !stateChanged) {
      // battery_calculator_get_percent(): charging never goes down, discharging never up, 1 % per sample at most.
      if (chg ? pct < last : pct > last) pct = last;
      if (pct > last + 1) pct = last + 1;
      if (pct < last - 1) pct = last - 1;
    }
    if (pct > 100) pct = 100;
    if (pct < 0) pct = 0;
    b.pct = static_cast<int8_t>(pct);
  }
  {
    const rt_base_t level = rt_hw_interrupt_disable();
    g_bat.mv = b.mv;
    g_bat.pct = b.pct;
    g_bat.charging = b.charging;
    g_bat.usb = b.usb;
    rt_hw_interrupt_enable(level);
  }
  if (usbChanged) {
    input::Event e;
    e.kind = input::Kind::Usb;
    e.action = usb ? input::Action::On : input::Action::Off;
    e.tMs = os::now_ms();
    input::post(e);
  }
}

void usbPinIrq(void*) {
  g_batKick = true;
  rt_sem_release(&g_batSem);
}

void powerWorker(void*) {
  bool first = true;
  rt_tick_t lastV = 0;
  for (;;) {
    rt_int32_t wait = RT_WAITING_FOREVER;
    const uint32_t periodMs = g_saver ? kSaverBatPeriodMs : kBatPeriodMs;  // 超省电模式: fewer wakes
    if (!g_batParked) {
      const rt_tick_t period = rt_tick_from_millisecond(periodMs);
      const rt_tick_t since = rt_tick_get() - lastV;
      wait = first ? 0 : (since >= period ? 0 : static_cast<rt_int32_t>(period - since));
    }
    if (wait) rt_sem_take(&g_batSem, wait);
    ensureConsoleHook();
    if (g_touchResume) {
      g_touchResume = false;
      const rt_tick_t t0 = rt_tick_get();
      const rt_err_t r = bsp_touch_set_sleep(false);
      BOBO_LOGI(kTag, "touch resume %d in %lu ms", static_cast<int>(r), static_cast<unsigned long>(rt_tick_get() - t0));
    }
    if (g_batParked) {
      first = true;
      continue;
    }
    const bool dueV = first || g_batKick || rt_tick_get() - lastV >= rt_tick_from_millisecond(periodMs);
    g_batKick = false;
    if (dueV) {
      lastV = rt_tick_get();
      first = false;
    }
    publishBattery(dueV);
  }
}

}  // namespace

// ---- Constraint -------------------------------------------------------------------------------------------------
void hold(Tier t, const char* why) {
  const uint8_t m = pmModeFor(t);
  const uint8_t ti = static_cast<uint8_t>(t);
  bool raise = false;
  {
    const rt_base_t level = rt_hw_interrupt_disable();
    ++g_count[ti];
    holderAdd(why, t, +1);
    raise = t == Tier::T0_Active && g_count[ti] == 1 && g_started && g_cpuLevel < 3;
    rt_hw_interrupt_enable(level);
  }
  if (m < PM_SLEEP_MODE_MAX) rt_pm_request(m);
  if (raise && !rt_interrupt_get_nest()) uiScenario(true);  // full speed for the holder (T0)
}

void drop(Tier t, const char* why) {
  const uint8_t m = pmModeFor(t);
  const uint8_t ti = static_cast<uint8_t>(t);
  bool lower = false;
  {
    const rt_base_t level = rt_hw_interrupt_disable();
    if (g_count[ti]) --g_count[ti];
    holderAdd(why, t, -1);
    lower = t == Tier::T0_Active && g_count[ti] == 0 && g_started && g_cpuLevel < 3;
    rt_hw_interrupt_enable(level);
  }
  if (m < PM_SLEEP_MODE_MAX) rt_pm_release(m);
  if (lower && !rt_interrupt_get_nest() && epd_panel_idle()) applyLevel(g_cpuLevel);  // back to the requested level
}

bool start() {
  if (g_started) return true;
  if (!rt_device_find("pm")) {
    BOBO_LOGE(kTag, "rt_pm not initialised (BSP_USING_PM off?)");
    return false;
  }
  rt_sem_init(&g_batSem, "pwr", 0, RT_IPC_FLAG_FIFO);
  // VBUS detect / charger STAT (bsp_epd_charge.c: STAT1 has an external pull-up).
  rt_pin_mode(kUsbPin, PIN_MODE_INPUT);
  rt_pin_mode(kChgPin, PIN_MODE_INPUT);
  g_usbIrq = rt_pin_attach_irq(kUsbPin, PIN_IRQ_MODE_RISING_FALLING, usbPinIrq, nullptr) == RT_EOK &&
             rt_pin_irq_enable(kUsbPin, PIN_IRQ_ENABLE) == RT_EOK;
  {
    bool usb = false, chg = false;
    readPins(usb, chg);
    g_bat.usb = usb;
    g_bat.charging = chg;
    if (usb) {  // the frame layer's isUsbConnected() starts false: tell it the plug state found at boot
      input::Event e;
      e.kind = input::Kind::Usb;
      e.action = input::Action::On;
      e.tMs = os::now_ms();
      input::post(e);
    }
  }
  // The UI starts at full speed (platform epd_power_init: PM_SCENARIO_UI).
  uiScenario(true);
  g_cpuLevel = 3;
  // KEY1 = PA34 (all three keys pull it, buttons.c): DEEP wake pin.
  g_keyPin = HAL_HPAON_QueryWakeupPin(GET_GPIO_INSTANCE(BSP_KEY1_PIN), GET_GPIOx_PIN(BSP_KEY1_PIN));
  if (g_keyPin >= 0 && pm_enable_pin_wakeup(static_cast<uint8_t>(g_keyPin), AON_PIN_MODE_POS_EDGE) == RT_EOK) {
#ifdef HPSYS_AON_WSR_PIN_FIRST_POS
    g_keyMask = 1UL << (HPSYS_AON_WSR_PIN_FIRST_POS + g_keyPin);
#else
    g_keyMask = 1UL << g_keyPin;
#endif
  } else {
    BOBO_LOGE(kTag, "KEY1 (PA%d) is not a wake pin: DEEP disabled", BSP_KEY1_PIN);
  }
  g_console = rt_console_get_device();
  if (rt_sem_init(&g_spinSem, "pwrspin", 0, RT_IPC_FLAG_FIFO) == RT_EOK) {
    rt_thread_t sp = rt_thread_create("bobo_spin", spinThread, nullptr, 1024, RT_THREAD_PRIORITY_MAX - 2, 5);
    if (sp && rt_thread_startup(sp) == RT_EOK) g_spinReady = true;
  }
  ensureConsoleHook();
  if (g_spinReady) rt_sem_release(&g_spinSem);  // the boot hold below spins too
  g_consoleRx = rt_tick_get() | 1u;  // the boot counts as console activity: a host attached at boot gets its hold
  g_statSinceGt = HAL_GTIMER_READ();
  g_statSinceTick = rt_tick_get();
  rt_pm_notify_set(pmNotify, nullptr);
  rt_pm_override_mode_select(selectMode);
  g_tier = Tier::T1_ReadingIdle;
  g_started = true;
  rt_thread_t th = rt_thread_create("bobo_pwr", powerWorker, nullptr, 2048, RT_THREAD_PRIORITY_HIGH + 2, 10);
  if (th) rt_thread_startup(th);
  BOBO_LOGI(kTag, "rt_pm on: T1 LIGHT >= 2 ms, T2 DEEP >= 30 ms; wake pin %d mask 0x%08lx; usb irq %d; reset %s",
            g_keyPin, static_cast<unsigned long>(g_keyMask), g_usbIrq ? 1 : 0, resetReasonName(g_reason));
  return true;
}

bool started() { return g_started; }
void quietFor(uint32_t seconds) {
  g_quietUntil = seconds ? ((rt_tick_get() + rt_tick_from_millisecond(seconds * 1000u)) | 1u) : 0;
}
bool wokeByRtc() { return g_reason == ResetReason::Wake && (g_reset.pmuWsr & PMUC_WSR_RTC); }
void setAuto(bool on) { g_autoMode = on ? 1 : 0; }
bool autoOn() { return g_autoMode != 0; }
void setAutoMode(uint8_t m) { g_autoMode = m > 2 ? 2 : m; }
uint8_t autoMode() { return g_autoMode; }
void setConsoleHold(uint32_t ms) { g_holdMs = ms; }
uint32_t consoleHold() { return g_holdMs; }
uint16_t count(Tier t) { return g_count[static_cast<uint8_t>(t)]; }
uint32_t lastKeyWakeTick() { return g_lastKeyWakeTick; }
void kickBattery() {
  g_batKick = true;
  if (g_started) rt_sem_release(&g_batSem);
}

// ---- 超省电模式 ----------------------------------------------------------------------------------------------------
#ifndef TOUCH_IRQ_PIN
#define TOUCH_IRQ_PIN 2  // boards/sf32lb57-epd-gyd7n6/Kconfig.board (FT5446 INT, PA02)
#endif
// The FT5446 INT as an HPAON wake pin for DEEP, on its GPIO interrupt's edge (bsp_touch_ft5446.c: falling). Asked once:
// a pin the SoC cannot wake from keeps the saver at LIGHT (touch must keep turning pages) unless keys-only is forced.
void armTouchWake(bool on) {
  if (g_touchPin == -2) {
    g_touchPin = HAL_HPAON_QueryWakeupPin(GET_GPIO_INSTANCE(TOUCH_IRQ_PIN), GET_GPIOx_PIN(TOUCH_IRQ_PIN));
    if (g_touchPin < 0) g_touchPin = -1;
    BOBO_LOGI(kTag, "saver: touch IRQ PA%d %s %d", TOUCH_IRQ_PIN,
              g_touchPin >= 0 ? "is HPAON wake pin" : "is no wake pin (DEEP needs keys-only)", g_touchPin);
  }
  if (g_touchPin < 0 || on == g_touchArmed) return;
  if (on) {
    if (pm_enable_pin_wakeup(static_cast<uint8_t>(g_touchPin), AON_PIN_MODE_NEG_EDGE) == RT_EOK) {
#ifdef HPSYS_AON_WSR_PIN_FIRST_POS
      g_touchMask = 1UL << (HPSYS_AON_WSR_PIN_FIRST_POS + g_touchPin);
#else
      g_touchMask = 1UL << g_touchPin;
#endif
      g_touchArmed = true;
    } else {
      BOBO_LOGE(kTag, "saver: touch wake pin %d refused", g_touchPin);
    }
  } else {
    g_touchArmed = false;
    g_touchMask = 0;
    pm_disable_pin_wakeup(static_cast<uint8_t>(g_touchPin));
  }
}

void setSaver(bool on) {
  if (!g_started || on == g_saver) return;
  if (on) {
    if (!g_locked) armTouchWake(true);  // the lock arms it on its way out (leaveTier)
    g_saver = true;
  } else {
    g_saver = false;
    armTouchWake(false);
  }
  rt_sem_release(&g_batSem);  // the battery period follows
  BOBO_LOGI(kTag, "saver %s: DEEP between pages %s (touch wake %s, light %s)", on ? "on" : "off",
            !on ? "-" : (g_saverDeep && (g_touchArmed || g_saverKeysOnly)) ? "on" : "off (LIGHT)",
            g_touchArmed ? "armed" : g_touchPin == -1 ? "none" : "off", g_saverDeepLit ? "kept across DEEP" : "LIGHT");
}
bool saverOn() { return g_saver; }
void saverLight(bool lit) { g_saverLit = lit; }
void saverLightLost() {
  if (!g_saverDeepLit) return;
  g_saverDeepLit = false;
  BOBO_LOGE(kTag, "saver: the front light did not survive DEEP - DEEP only while it is off from now on");
}
bool saverDeepNow() {
  return g_saver && g_saverDeep && (g_touchArmed || (g_touchPin == -1 && (g_saverKeysOnly || g_gpioWake >= 0))) &&
         (!g_saverLit || g_saverDeepLit);
}
uint32_t touchWakes() { return g_wTouch + g_gpioHits; }
bool saverProbing() { return g_saver && !g_touchArmed && g_gpioWake == 0 && !g_saverKeysOnly; }

// input.cpp's touch thread, on the first DOWN of a contact (thread context).
void noteTouchDown() {
  if (!g_saver || g_touchArmed || g_lastMode != PM_SLEEP_MODE_DEEP) return;
  const uint32_t sinceExit = gtToMs(HAL_GTIMER_READ() - g_lastExitGt);
  if (sinceExit > 100) return;  // not the first thing after a DEEP exit: no evidence either way
  const uint32_t wsr = g_lastWsr;
  if ((wsr & HPSYS_AON_WSR_GPIO1) && !(wsr & g_keyMask)) {
    ++g_gpioHits;
    if (g_gpioWake != 1) {
      g_gpioWake = 1;
      BOBO_LOGI(kTag, "saver: the touch IRQ wakes DEEP (GPIO1, wsr 0x%08lx, contact %lu ms after the exit)",
                static_cast<unsigned long>(wsr), static_cast<unsigned long>(sinceExit));
    }
  } else if (g_gpioWake == 0 && ++g_gpioMisses >= 2) {
    g_gpioWake = -1;
    BOBO_LOGE(kTag, "saver: a touch waited for an unrelated wake (wsr 0x%08lx) twice - LIGHT between pages from now on",
              static_cast<unsigned long>(wsr));
  }
}

Residency residency() {
  Residency r{};
  const rt_base_t level = rt_hw_interrupt_disable();
  const ModeStat l = g_stat[PM_SLEEP_MODE_LIGHT], d = g_stat[PM_SLEEP_MODE_DEEP];
  r.sinceMs = static_cast<uint32_t>(rt_tick_get() - g_statSinceTick);
  r.idleCount = g_stat[PM_SLEEP_MODE_IDLE].count;
  r.lightCount = l.count;
  r.deepCount = d.count;
  r.wKey = g_wKey;
  r.wRtc = g_wRtc;
  r.wLptim = g_wLptim;
  r.wGpio = g_wGpio;
  r.wOther = g_wOther;
  rt_hw_interrupt_enable(level);
  r.lightMs = gtToMs(l.gt);
  r.deepMs = gtToMs(d.gt);
  return r;
}
void resetResidency() {
  const rt_base_t level = rt_hw_interrupt_disable();
  memset(g_stat, 0, sizeof(g_stat));
  g_wKey = g_wRtc = g_wLptim = g_wGpio = g_wOther = 0;
  g_statSinceGt = HAL_GTIMER_READ();
  g_statSinceTick = rt_tick_get();
  rt_hw_interrupt_enable(level);
}

void printStat() {
  const Residency r = residency();
  const Battery b = battery();
  rt_kprintf("BOBO_PWR tier=T%u auto=%d hold=%lums console_active=%d locked=%d cpu=%lu Hz level=%u\n",
             static_cast<unsigned>(g_tier), static_cast<unsigned>(g_autoMode), static_cast<unsigned long>(g_holdMs),
             consoleActive() ? 1 : 0, g_locked ? 1 : 0, static_cast<unsigned long>(cpuHz()),
             static_cast<unsigned>(g_cpuLevel));
  rt_kprintf("BOBO_PWR constraints T0=%u T1=%u T2=%u T3=%u | rt_pm requests none=%u idle=%u light=%u deep=%u\n",
             g_count[0], g_count[1], g_count[2], g_count[3], rt_pm_sleep_mode_state_get(PM_SLEEP_MODE_NONE),
             rt_pm_sleep_mode_state_get(PM_SLEEP_MODE_IDLE), rt_pm_sleep_mode_state_get(PM_SLEEP_MODE_LIGHT),
             rt_pm_sleep_mode_state_get(PM_SLEEP_MODE_DEEP));
  for (const auto& h : g_holders)
    if (h.n) rt_kprintf("BOBO_PWR   holder T%u x%u %s\n", h.tier, h.n, h.why ? h.why : "?");
  if (g_saver)
    rt_kprintf("BOBO_PWR saver on: deep_now=%d touch_pin=%d armed=%d gpiowake=%d (hits %lu misses %u) lit=%d "
               "deep_lit=%d\n",
               saverDeepNow() ? 1 : 0, g_touchPin, g_touchArmed ? 1 : 0, static_cast<int>(g_gpioWake),
               static_cast<unsigned long>(g_gpioHits), static_cast<unsigned>(g_gpioMisses), g_saverLit ? 1 : 0,
               g_saverDeepLit ? 1 : 0);
  const uint32_t awake = r.sinceMs > r.lightMs + r.deepMs ? r.sinceMs - r.lightMs - r.deepMs : 0;
  rt_kprintf(
      "BOBO_PWR residency over %lu ms: light %lu ms (%lu.%lu%%, n=%lu) deep %lu ms (%lu.%lu%%, n=%lu) "
      "awake+idle %lu ms | wakes key=%lu rtc=%lu lptim=%lu gpio=%lu other=%lu last_wsr=0x%08lx\n",
      static_cast<unsigned long>(r.sinceMs), static_cast<unsigned long>(r.lightMs),
      static_cast<unsigned long>(r.sinceMs ? r.lightMs * 100ull / r.sinceMs : 0),
      static_cast<unsigned long>(r.sinceMs ? r.lightMs * 1000ull / r.sinceMs % 10 : 0),
      static_cast<unsigned long>(r.lightCount), static_cast<unsigned long>(r.deepMs),
      static_cast<unsigned long>(r.sinceMs ? r.deepMs * 100ull / r.sinceMs : 0),
      static_cast<unsigned long>(r.sinceMs ? r.deepMs * 1000ull / r.sinceMs % 10 : 0),
      static_cast<unsigned long>(r.deepCount), static_cast<unsigned long>(awake), static_cast<unsigned long>(r.wKey),
      static_cast<unsigned long>(r.wRtc), static_cast<unsigned long>(r.wLptim), static_cast<unsigned long>(r.wGpio),
      static_cast<unsigned long>(r.wOther), static_cast<unsigned long>(g_lastWsr));
  rt_kprintf("BOBO_PWR battery mv=%u pct=%d usb=%d charging=%d raw=%lu.%lu mV samples=%lu errors=%lu age=%lu ms\n", b.mv,
             b.pct, b.usb ? 1 : 0, b.charging ? 1 : 0, static_cast<unsigned long>(g_lastRawTenthMv / 10),
             static_cast<unsigned long>(g_lastRawTenthMv % 10), static_cast<unsigned long>(g_batSamples),
             static_cast<unsigned long>(g_batErrors),
             static_cast<unsigned long>(g_lastSampleTick ? rt_tick_get() - g_lastSampleTick : 0));
  ensureConsoleHook();
  rt_kprintf("BOBO_PWR console rx_ind=%lu rx_seen=%lu hook_fixes=%lu held_selects=%lu sleeps_within_1s_of_rx=%lu "
             "spin=%d runs=%lu scr=0x%08lx dwcfgr=0x%08lx\n",
             static_cast<unsigned long>(g_rxInd), static_cast<unsigned long>(g_rxSeen),
             static_cast<unsigned long>(g_hookFixes), static_cast<unsigned long>(g_selHeld),
             static_cast<unsigned long>(g_selSleepRecentRx), g_spinEnabled ? 1 : 0,
             static_cast<unsigned long>(g_spinRuns), static_cast<unsigned long>(SCB->SCR),
             static_cast<unsigned long>(hwp_hpsys_rcc->DWCFGR));
  rt_kprintf("BOBO_PWR reset=%s boot_mode=%u pmu_wsr=0x%08lx marker=0x%08lx\n", resetReasonName(g_reason),
             g_reset.bootMode, static_cast<unsigned long>(g_reset.pmuWsr), static_cast<unsigned long>(g_reset.marker));
}

// Battery stability: n back-to-back ADC reads (console thread; the ADC driver serializes with the key ladder).
void batteryBurst(int n, int gapMs) {
  uint32_t mn = 0xFFFFFFFFu, mx = 0;
  uint64_t sum = 0, sq = 0;
  int ok = 0;
  for (int i = 0; i < n; ++i) {
    uint32_t v = 0;
    const rt_tick_t t0 = rt_tick_get();
    if (sampleVoltage(v)) {
      ++ok;
      mn = v < mn ? v : mn;
      mx = v > mx ? v : mx;
      sum += v;
      sq += static_cast<uint64_t>(v) * v;
      if (n <= 20)
        rt_kprintf("BOBO_BAT i=%d raw=%lu.%lu mV read_ms=%lu\n", i, static_cast<unsigned long>(v / 10),
                   static_cast<unsigned long>(v % 10), static_cast<unsigned long>(rt_tick_get() - t0));
    }
    if (gapMs > 0) rt_thread_mdelay(gapMs);
  }
  if (!ok) {
    rt_kprintf("BOBO_BAT no sample\n");
    return;
  }
  const double mean = static_cast<double>(sum) / ok;
  const double var = static_cast<double>(sq) / ok - mean * mean;
  const double sd = var > 0 ? __builtin_sqrt(var) : 0.0;
  rt_kprintf("BOBO_BAT n=%d mean=%ld.%ld mV min=%lu.%lu max=%lu.%lu sd=%ld.%02ld mV\n", ok,
             static_cast<long>(mean / 10), static_cast<long>(static_cast<long>(mean) % 10),
             static_cast<unsigned long>(mn / 10), static_cast<unsigned long>(mn % 10),
             static_cast<unsigned long>(mx / 10), static_cast<unsigned long>(mx % 10), static_cast<long>(sd / 10),
             static_cast<long>(static_cast<long>(sd * 10) % 100));
}

}  // namespace sifli

// ---- extensions -------------------------------------------------------------------------------------------------
uint8_t setCpuLevel(uint8_t level) {
  using namespace sifli;
  if (level > 3) level = 3;
  if (!g_started) return g_cpuLevel;
  if (level >= 3) {
    applyLevel(3);
    g_cpuLevel = 3;
  } else if (g_count[0] == 0 && epd_panel_idle()) {  // a T0 holder keeps full speed; never under a refresh
    applyLevel(level);
    g_cpuLevel = level;
  }
  return g_cpuLevel;
}
uint8_t cpuLevel() { return sifli::g_cpuLevel; }
uint32_t cpuHz() { return HAL_RCC_GetHCLKFreq(CORE_ID_HCPU); }

bool enterTier(Tier t) {
  using namespace sifli;
  if (!g_started) return false;
  if (t == Tier::T3_Off) {
    // board_service.c power_finish(): the shared key line must be up before a level wake is armed.
    for (int i = 0; i < 300 && keyPressed(); ++i) rt_thread_mdelay(10);
    if (keyPressed() || !epd_panel_idle() || g_keyPin < 0) {
      BOBO_LOGE(kTag, "hibernate refused: key=%d panel_idle=%d pin=%d", keyPressed() ? 1 : 0, epd_panel_idle() ? 1 : 0,
                g_keyPin);
      return false;
    }
    for (uint8_t i = 0; i < PMUC_WSR_PIN_NUM; ++i)
      if (i != static_cast<uint8_t>(g_keyPin)) HAL_PMU_DisablePinWakeup(i);
    if (g_rtcArmed)
      HAL_PMU_EnableRtcWakeup();
    else
      HAL_PMU_DisableRtcWakeup();
    HAL_PMU_EnablePinWakeup(static_cast<uint8_t>(g_keyPin), AON_PIN_MODE_HIGH);
    rt_pm_request(PM_SLEEP_MODE_IDLE);
    g_batParked = true;
    const bool touchHeld = bsp_touch_power_hold_begin() == RT_EOK;
    if (touchHeld) BSP_TP_PowerDown();
    BOBO_LOGI(kTag, "hibernate: wake on PA%d high%s", BSP_KEY1_PIN, g_rtcArmed ? " or RTC alarm" : "");
    rt_thread_mdelay(20);  // the log line out of the UART
    const rt_base_t level = rt_hw_interrupt_disable();
    if (!keyPressed()) HAL_PMU_EnterHibernate();
    rt_hw_interrupt_enable(level);
    // Returned: not hibernated.
    if (touchHeld) {
      BSP_TP_PowerUp();
      bsp_touch_power_hold_end();
    }
    bsp_touch_set_sleep(false);
    g_batParked = false;
    rt_pm_release(PM_SLEEP_MODE_IDLE);
    pm_enable_pin_wakeup(static_cast<uint8_t>(g_keyPin), AON_PIN_MODE_POS_EDGE);
    BOBO_LOGE(kTag, "hibernate returned");
    return false;
  }
  if (t != Tier::T2_Locked) {
    leaveTier();
    return true;
  }
  if (g_locked) return true;
  // Platform "wallpaper sleep" (board_pm_set_system_sleep + epd_power.c): touch IC to hibernate, battery
  // sampling parked, the UI scenario released (HCPU to the idle level), DEEP policy. The panel has already
  // dropped its rails after the lock frame (driver power-off thread); Wi-Fi/BT are the caller's (their leases).
  const rt_tick_t t0 = rt_tick_get();
  armTouchWake(false);  // 超省电模式: the hibernating touch IC is no wake source of the lock (leaveTier re-arms it)
  const rt_err_t tp = bsp_touch_set_sleep(true);
  g_batParked = true;
  rt_sem_release(&g_batSem);
  if (g_lockCpuLow) setCpuLevel(1);  // 48 MHz while locked (platform: PM_SCENARIO_UI released)
  g_locked = true;
  g_tier = Tier::T2_Locked;
  BOBO_LOGI(kTag, "T2: touch sleep %d, battery parked, cpu level %u, DEEP armed (%lu ms)", static_cast<int>(tp),
            g_cpuLevel, static_cast<unsigned long>(rt_tick_get() - t0));
  return true;
}

void leaveTier() {
  using namespace sifli;
  if (!g_locked) return;
  g_locked = false;
  uiScenario(true);
  g_cpuLevel = 3;
  g_tier = Tier::T1_ReadingIdle;
  // FT5446 resume = reset + 200 ms: on the worker, not in front of the first frame.
  g_touchResume = true;
  if (g_saver) armTouchWake(true);  // 超省电模式: the touch IRQ wakes DEEP between pages again
  g_batParked = false;
  g_batKick = true;
  rt_sem_release(&g_batSem);
}

Tier tier() { return sifli::g_tier; }

bool armRtcWake(uint32_t seconds) {
  using namespace sifli;
  RTC_HandleTypeDef h{};
  h.Instance = hwp_rtc;
  if (!seconds) {
    HAL_RTC_DeactivateAlarm(&h);
    pm_disable_rtc_wakeup();
    g_rtcArmed = false;
    return true;
  }
  if (seconds > 86399) return false;
  RTC_TimeTypeDef now{};
  RTC_DateTypeDef date{};
  if (HAL_RTC_GetTime(&h, &now, RTC_FORMAT_BIN) != HAL_OK) return false;
  HAL_RTC_GetDate(&h, &date, RTC_FORMAT_BIN);  // unlocks the shadow registers after GetTime
  uint32_t s = now.Hours * 3600u + now.Minutes * 60u + now.Seconds + seconds;
  s %= 86400u;
  RTC_AlarmTypeDef a{};
  a.AlarmTime.Hours = static_cast<uint8_t>(s / 3600u);
  a.AlarmTime.Minutes = static_cast<uint8_t>(s / 60u % 60u);
  a.AlarmTime.Seconds = static_cast<uint8_t>(s % 60u);
  // drv_rtc.c's alarm: date/month/weekday ignored, sub-second match relaxed.
  a.AlarmMask = RTC_ALRMDR_MSKD | RTC_ALRMDR_MSKM | RTC_ALRMDR_MSKWD | (10 << RTC_ALRMDR_MSKSS_Pos);
  if (HAL_RTC_SetAlarm(&h, &a, RTC_FORMAT_BIN) != HAL_OK) return false;
  pm_enable_rtc_wakeup();
  g_rtcArmed = true;
  BOBO_LOGI(kTag, "RTC alarm in %lu s (%02u:%02u:%02u)", static_cast<unsigned long>(seconds), a.AlarmTime.Hours,
            a.AlarmTime.Minutes, a.AlarmTime.Seconds);
  return true;
}

ResetReason resetReason() { return sifli::g_reason; }
ResetInfo resetInfo() { return sifli::g_reset; }
const char* resetReasonName(ResetReason r) {
  switch (r) {
    case ResetReason::PowerOn:
      return "PowerOn";
    case ResetReason::Wake:
      return "Wake";
    case ResetReason::Watchdog:
      return "Watchdog";
    case ResetReason::Panic:
      return "Panic";
    case ResetReason::Software:
      return "Software";
    case ResetReason::Brownout:
      return "Brownout";
  }
  return "?";
}
void noteRestart(ResetReason why) {
  const uint32_t m = sifli::kMarkerMagic | static_cast<uint8_t>(why);
  g_resetMarker[0] = m;
  g_resetMarker[1] = ~m;
  SCB_CleanDCache_by_Addr(const_cast<uint32_t*>(g_resetMarker), sizeof(g_resetMarker));
  __DSB();
}

Battery battery() {
  const rt_base_t level = rt_hw_interrupt_disable();
  Battery b{sifli::g_bat.mv, sifli::g_bat.pct, sifli::g_bat.charging, sifli::g_bat.usb};
  rt_hw_interrupt_enable(level);
  return b;
}

}  // namespace bobo::power

// Before main(): the PMU boot mode is known after rt_application_init_power_on_mode (components init).
static int bobo_power_capture_reset() {
  bobo::power::sifli::captureReset();
  const auto i = bobo::power::resetInfo();
  rt_kprintf("BOBO_PWR boot reset=%s boot_mode=%u pmu_wsr=0x%08lx marker=0x%08lx\n",
             bobo::power::resetReasonName(bobo::power::resetReason()), i.bootMode,
             static_cast<unsigned long>(i.pmuWsr), static_cast<unsigned long>(i.marker));
  return 0;
}
INIT_ENV_EXPORT(bobo_power_capture_reset);

// ---- console ------------------------------------------------------------------------------------------------------
static void bobo_pwr(int argc, char** argv) {
  using namespace bobo::power;
  const char* c = argc > 1 ? argv[1] : "stat";
  if (!strcmp(c, "stat")) {
    sifli::printStat();
  } else if (!strcmp(c, "auto") && argc > 2) {
    sifli::setAutoMode(!strcmp(argv[2], "battery") ? 2 : (!strcmp(argv[2], "on") || !strcmp(argv[2], "1")) ? 1 : 0);
    rt_kprintf("BOBO_PWR auto=%u (0 off, 1 on, 2 on battery only)\n", sifli::autoMode());
  } else if (!strcmp(c, "hold") && argc > 2) {
    sifli::setConsoleHold(static_cast<uint32_t>(strtoul(argv[2], nullptr, 10)));
    rt_kprintf("BOBO_PWR hold=%lu ms\n", static_cast<unsigned long>(sifli::consoleHold()));
  } else if (!strcmp(c, "quiet") && argc > 2) {
    // The console hold off for <s> seconds (measuring T1/T2 with the host attached); afterwards a received byte
    // keeps the system awake again, so the console comes back by itself.
    const uint32_t s = static_cast<uint32_t>(strtoul(argv[2], nullptr, 10));
    sifli::g_quietUntil = (rt_tick_get() + rt_tick_from_millisecond(s * 1000u)) | 1u;
    rt_kprintf("BOBO_PWR console hold off for %lu s\n", static_cast<unsigned long>(s));
  } else if (!strcmp(c, "spin") && argc > 2) {
    sifli::g_spinEnabled = !strcmp(argv[2], "on") || !strcmp(argv[2], "1");
    rt_kprintf("BOBO_PWR console spinner %d\n", sifli::g_spinEnabled ? 1 : 0);
  } else if (!strcmp(c, "lockcpu") && argc > 2) {
    sifli::g_lockCpuLow = atoi(argv[2]) != 0;
    rt_kprintf("BOBO_PWR T2 lowers the HCPU: %d\n", sifli::g_lockCpuLow ? 1 : 0);
  } else if (!strcmp(c, "clear")) {
    sifli::resetResidency();
    rt_kprintf("BOBO_PWR residency cleared\n");
  } else if (!strcmp(c, "cpu") && argc > 2) {
    const uint8_t l = setCpuLevel(static_cast<uint8_t>(atoi(argv[2])));
    rt_thread_mdelay(20);  // a lowered run mode is applied by rt_pm at the next idle
    rt_kprintf("BOBO_PWR cpu level=%u hclk=%lu Hz\n", l, static_cast<unsigned long>(cpuHz()));
  } else if (!strcmp(c, "rtc") && argc > 2) {
    rt_kprintf("BOBO_PWR rtc %s\n", armRtcWake(static_cast<uint32_t>(strtoul(argv[2], nullptr, 10))) ? "ok" : "failed");
  } else if (!strcmp(c, "saver")) {
    // 超省电模式's sleep (the setting itself is 设置 › 显示与锁屏 › 超省电模式): bobo_pwr saver [on|off|deep on|off|
    // keysonly on|off|lit on|off]. "on"/"off" switch the platform part only (no setting saved).
    const char* a = argc > 2 ? argv[2] : "";
    const bool v = argc > 3 && (!strcmp(argv[3], "on") || !strcmp(argv[3], "1"));
    if (!strcmp(a, "on") || !strcmp(a, "off")) {
      sifli::setSaver(!strcmp(a, "on"));
    } else if (!strcmp(a, "deep") && argc > 3) {
      sifli::g_saverDeep = v;
    } else if (!strcmp(a, "keysonly") && argc > 3) {
      sifli::g_saverKeysOnly = v;
    } else if (!strcmp(a, "lit") && argc > 3) {
      sifli::g_saverDeepLit = v;
    } else if (!strcmp(a, "gpiowake") && argc > 3) {  // on: touch wakes DEEP (no probe); off: LIGHT; probe: ask again
      sifli::g_gpioWake = !strcmp(argv[3], "probe") ? 0 : v ? 1 : -1;
      sifli::g_gpioMisses = 0;
    }
    rt_kprintf("BOBO_PWR saver=%d deep=%d keysonly=%d deep_lit=%d lit=%d touch_pin=%d armed=%d gpiowake=%d "
               "(hits %lu, misses %u) deep_now=%d touch_wakes=%lu\n",
               sifli::g_saver ? 1 : 0, sifli::g_saverDeep ? 1 : 0, sifli::g_saverKeysOnly ? 1 : 0,
               sifli::g_saverDeepLit ? 1 : 0, sifli::g_saverLit ? 1 : 0, sifli::g_touchPin, sifli::g_touchArmed ? 1 : 0,
               static_cast<int>(sifli::g_gpioWake), static_cast<unsigned long>(sifli::g_gpioHits),
               static_cast<unsigned>(sifli::g_gpioMisses), sifli::saverDeepNow() ? 1 : 0,
               static_cast<unsigned long>(sifli::g_wTouch));
  } else if (!strcmp(c, "bat")) {
    sifli::batteryBurst(argc > 2 ? atoi(argv[2]) : 10, argc > 3 ? atoi(argv[3]) : 0);
  } else if (!strcmp(c, "reboot")) {
    const bool panic = argc > 2 && !strcmp(argv[2], "panic");
    rt_kprintf("BOBO_PWR reboot %s\n", panic ? "panic (null call)" : "soft");
    rt_thread_mdelay(50);
    if (panic) {
      void (*volatile f)(void) = nullptr;
      f();  // HardFault -> fault_sifli.cpp hook -> noteRestart(Panic) -> reset
    }
    noteRestart(ResetReason::Software);
    rt_hw_cpu_reset();
  } else {
    rt_kprintf(
        "usage: bobo_pwr [stat] | auto on|off | hold <ms> | clear | cpu <0-3> | rtc <s> | bat [n] [gap_ms] | "
        "saver [on|off|deep on|off|keysonly on|off|lit on|off] | reboot [soft|panic]\n");
  }
}
MSH_CMD_EXPORT(bobo_pwr, power: stat / auto / hold / clear / cpu / rtc / bat / saver / reboot);
