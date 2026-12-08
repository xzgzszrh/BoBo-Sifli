// bobo-sifli SF-PWR: power for BoBo on the SF32LB57 - HalPowerManager (battery, lock, power-off), and the parts of
// src/main.cpp that drive sleep on ESP32 (loop(): wake-press swallow, screenshot chord, auto-sleep timeout, power key
// through the shared power::pollKey, FORCE_REFRESH short press, USB plug repaint; enterDeepSleep()), on SiFli's
// tiers (hal/sifli/power_backend.cpp):
//   T1  between passes the system sleeps in LIGHT (rt_pm, RAM and touch IRQ alive); past 3 s without activity the
//       loop's wait grows to 1 s (ESP32 drops to 80 MHz and 50 ms slices instead).
//   T2  the lock. BoBo's own lock screen (SleepActivity, unchanged, via the 画报 plan as on ESP32) is pushed ON TOP
//       of the screen in front instead of replacing the stack (ESP32's goToSleep() tears it down because a deep
//       sleep wake is a reboot); Wi-Fi off, panel asleep, then DEEP with RAM kept (touch IC asleep, battery
//       sampling parked, HCPU at the idle level). The power key (KEY1/PA34 wakes the chip; the ADC ladder names
//       the key) pops the lock screen: the reader/page under it comes back exactly as it was - no reboot, no
//       reload - with one clean (GC16) refresh, as ESP32's first paint after a wake.
//   T3  power-off (power key held 3 s, power::pollKey): 已关机 screen, card unmounted, hibernate; KEY1 (or the RTC
//       alarm) starts the device again (cold start with the splash, as on ESP32).
#include "power_sifli.h"

#include <GfxRenderer.h>
#include <HalCharger.h>
#include <HalDisplay.h>
#include <HalFrontlight.h>
#include <HalPowerManager.h>
#include <BatteryMonitor.h>
#include <Logging.h>
#include <bobo/display.h>
#include <bobo/input.h>
#include <bobo/os.h>
#include <bobo/power.h>
#include <bobo/storage.h>
#include <esp_sleep.h>
#include <finsh.h>
#include <rtthread.h>

#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>

#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "MappedInputManager.h"
#include "NetworkStartup.h"
#include "activities/ActivityManager.h"
#include "activities/RenderLock.h"
#include "activities/boot_sleep/SleepActivity.h"
#include "app/SharedApp.h"
#include "audio/LocalPlayback.h"
#include "bobo_app_sifli.h"
#include "pomodoro/Pomodoro.h"
#include "power_gate.h"
#include "poster/PosterStore.h"
#include "power/LoopSleep.h"
#include "power/Power.h"
#include "sifli_hal.h"
#include "util/ScreenshotUtil.h"

extern GfxRenderer renderer;
extern MappedInputManager mappedInputManager;
void toggleFrontlight();  // main.cpp's, in the SiFli entry (app/bobo_app_sifli.cpp)

HalPowerManager powerManager;

namespace {

using bobo::power::Tier;
namespace in = bobo::input;

// ---- main.cpp loop() state (power::LoopSleepState: the shared power::serviceLoopSleep reads and writes it) -------
unsigned long g_allowSleepAt = 0;  // allowSleepAt (2 s after the start / a wake)
bool g_wakePowerReleasePending = false;
// (P7: serviceLoopSleep clears its "power key seen up since the wake" after a RAM-keeping wake itself since
// feature/port e1a46e9b - SiFli's stand-in that held allowSleepAt ahead is gone with the 8394f753 snapshot.)
unsigned long g_lastActivity = 0;
uint32_t g_lastInputAt = 0;  // the last input (a wake press included): the background holds' 60 min run from it
bool g_loopBegun = false;
uint32_t g_idleWaitMs = 1000;

// ---- lock (T2) ---------------------------------------------------------------------------------------------------
volatile bool g_locked = false;
uint32_t g_lockedAt = 0;
uint32_t g_testWakeAt = 0;  // rt_tick of an injected power press (bobo_lock <s>, PWR:KEY test wake)
bool g_testRtc = false;     // the RTC alarm stands for the press
uint32_t g_rtcAtLock = 0;
uint32_t g_lockPrepMs = 0;
uint32_t g_locks = 0, g_wakes = 0;
// A console test lock turns automatic sleep on for itself and puts the previous state back after the wake frame
// (with `bobo_pwr auto off` the console receives reliably; LIGHT drops UART bytes).
bool g_restoreAutoPending = false;
uint8_t g_restoreAuto = 2;
// SF-INPUT (U11/U12): which power presses the lock acts on while it is being prepared / woken (app/power_gate.h).
bobo::app_sifli::LockGate g_gate;
uint32_t g_ignoredLock = 0, g_ignoredWake = 0;
volatile uint32_t g_wakeFrames = 0, g_lastWakeVisible = 0;  // wake frames on the glass (bobo_lockt)
// The first frame after a wake (BOBO_WAKE).
bool g_wakeReport = false;
uint32_t g_wakePress = 0, g_wakeAt = 0;
const char* g_wakeSrc = "";

// ---- 超省电模式 state (saverPass below) ---------------------------------------------------------------------------
constexpr uint32_t kSaverBoostMs = 1500;
constexpr uint32_t kSaverIdleWaitMs = 20000;
constexpr uint32_t kSaverProbeWaitMs = 2000;
std::optional<bobo::power::Constraint> g_saverBoost;  // T0: 240 MHz for the page just asked for (never across a lock)
uint32_t g_saverBoostUntil = 0;
bool g_saverOn = false;
uint32_t g_saverDeepSeen = 0;
uint32_t g_saverWakesSeen = 0;
uint32_t g_saverCpuAt = 0;

// ---- console requests (run on the UI loop) -----------------------------------------------------------------------
enum Req : int { kNone = 0, kLock, kOff, kPwrKey };
volatile int g_req = kNone;
volatile uint32_t g_reqArg = 0;
volatile bool g_reqRtc = false;

// main.cpp enterDeepSleep() on SiFli: the app's part is shared (bobo::app::beforeLockScreen / afterLockScreen, as on
// ESP32); no camera here, and the Bluetooth audio module is not shut down for the lock (RAM and the stack stay).
void enterSleep(bool fromTimeout, bool powerOff) {
  // HalPowerManager::Lock powerLock: the preparation runs at full speed; released before the tier, so T2 drops the
  // CPU to its idle level (v606 kept 240 MHz through the lock).
  std::optional<bobo::power::Constraint> full;
  full.emplace("enterDeepSleep", Tier::T0_Active);
  const uint32_t t0 = rt_tick_get();
  if (!powerOff) g_gate.beginLock(bobo::os::now_ms(), !fromTimeout);  // SF-INPUT: presses from now on are the lock's
  // The app's part before the lock screen (bobo-firmware app/SharedApp.h, as ESP32): the volume preference, the
  // audible bookmark (SF-AUDIO S4: the lock keeps the user's position and releases the speaker; the wake does not
  // start playing), the reader flag, 微信读书's position upload started, the clock floor. Only a power-off ends the run.
  bobo::app::beforeLockScreen(powerOff);
  if (!powerOff) poster::planSleep(activityManager.lockScreen(), fromTimeout);
  APP_STATE.showBootScreen = powerOff;
  APP_STATE.saveToFile();
  if (powerOff) {
    activityManager.abandonReaderContinuation();
    ::power::showOffScreen(renderer, mappedInputManager);
  } else {
    // SiFli keeps RAM: the lock screen goes on top, the stack under it stays (no onExit, nothing reloads) -
    // ActivityManager::lockKeepingStack (feature/port 0f5496ef, SF-PWR P2; BOBO_LOCK_KEEPS_RAM=1) draws it here.
    activityManager.lockKeepingStack(fromTimeout);
  }
  // The app's part behind the lock screen: a capsule recording closes its file, reading stats, the capsule upload
  // stops (retried after the wake), 微信读书's position upload gets up to 4 s - all before the radio goes off.
  bobo::app::afterLockScreen();
  // Platform wallpaper sleep: Wi-Fi off (a lease brings it back after the wake; ESP32's halt() is not used, the
  // device does not restart).
  NetworkStartup::radioOffNow();
  // SF-LIGHT: the front light goes off for the lock (T2) and the power-off (T3) - on ESP32 deep sleep cuts it; the
  // user's on/off choice is kept (isOn()) and the wake applies ESP32's boot rule (wakeUp below).
  Frontlight.suspend();
  display.settleBeforeSleep();
  display.deepSleep();
  if (powerOff) bobo::storage::prepareForDeepSleep();  // RAM is lost: the card is unmounted only before T3
  g_lockPrepMs = rt_tick_get() - t0;
  rt_kprintf("BOBO_PWR %s prepared in %lu ms (from %s)\n", powerOff ? "power-off" : "lock",
             static_cast<unsigned long>(g_lockPrepMs), fromTimeout ? "timeout" : "key");
  g_saverBoost.reset();  // 超省电模式: the lock key's own boost must not hold T0 (no DEEP) through the lock
  full.reset();
  powerManager.startDeepSleep(in::device(), powerOff      ? HalPowerManager::Shutdown::Off
                                             : fromTimeout ? HalPowerManager::Shutdown::Timeout
                                                           : HalPowerManager::Shutdown::Lock);
}

void wakeUp(const in::Event& press, bool realKey, const char* src) {
  const uint32_t t0 = rt_tick_get();
  g_gate.beginWake(bobo::os::now_ms());  // SF-INPUT: power presses until the wake frame is up are the wake's
  bobo::power::leaveTier();
  // SF-LIGHT: as ESP32's setup() after a deep-sleep wake (main.cpp: begin(..., frontlightOn && frontlightRestoreOnWake)),
  // at the level it had (the brightness and warmth stayed in RAM).
  Frontlight.resume(SETTINGS.frontlightOn != 0 && SETTINGS.frontlightRestoreOnWake != 0);
  display.begin(true);  // HalDisplay out of deepSleep(); the frames and the panel driver are as they were
  bobo::app_sifli::forceFullNextRefresh();  // the lock frame goes with one clean GC16 (ESP32 needsWakeRefresh)
  // The last-UI-frame record (v607: Home "unchanged", lock screen up 3.6 s) is dropped by wakeFromLock() below
  // (feature/port 0f5496ef, SF-PWR P6).
  if (realKey) {
    // As setup() after an ESP32 wake: the press is a held key without an edge, its release is swallowed.
    in::dispatch(press);
    in::update();
    in::update();
    g_wakePowerReleasePending = true;
  }
  g_allowSleepAt = bobo::os::now_ms() + 2000;
  g_lastActivity = bobo::os::now_ms();
  g_lastInputAt = g_lastActivity;
  HalDisplay::noteInput();
  bobo::app_sifli::noteInputEdge(press);
  activityManager.wakeFromLock();  // the screen under the lock frame, as it was; its first frame is always drawn
  g_locked = false;
  ++g_wakes;
  g_wakeReport = true;
  g_wakePress = press.tMs;
  g_wakeAt = t0;
  g_wakeSrc = src;
  const uint32_t kw = bobo::power::sifli::lastKeyWakeTick();
  rt_kprintf("BOBO_PWR wake src=%s locked_ms=%lu press->wake_start=%ld key_pm_exit->press=%ld leave_ms=%lu\n", src,
             static_cast<unsigned long>(t0 - g_lockedAt), static_cast<long>(t0 - press.tMs),
             realKey && kw && press.tMs >= kw && press.tMs - kw < 1000 ? static_cast<long>(press.tMs - kw) : -1L,
             static_cast<unsigned long>(rt_tick_get() - t0));
}

void reportWakeFrame() {
  if (!g_wakeReport) return;
  const auto tl = bobo::display::sifli::lastTimeline();
  if (!tl.visible || tl.submitStart < g_wakeAt) {
    if (rt_tick_get() - g_wakeAt > 5000u) g_wakeReport = false;
    return;
  }
  g_wakeReport = false;
  g_gate.wakeVisible(tl.visible);  // SF-INPUT: the wake is on the glass (+ settle, then the power key acts again)
  g_lastWakeVisible = tl.visible;
  ++g_wakeFrames;
  rt_kprintf("BOBO_WAKE src=%s press->visible=%ld press->submit=%ld scan=%s screen=%s\n", g_wakeSrc,
             static_cast<long>(tl.visible - g_wakePress), static_cast<long>(tl.submitStart - g_wakePress),
             bobo::display::sifli::lastDriverMode(),
             activityManager.stackNames().empty() ? "?" : activityManager.stackNames().back().c_str());
  bobo::power::sifli::printStat();
  if (g_restoreAutoPending) {
    g_restoreAutoPending = false;
    bobo::power::sifli::quietFor(0);
    bobo::power::sifli::setAutoMode(g_restoreAuto);
  }
}

void handleRequest() {
  const int r = g_req;
  if (r == kNone) return;
  g_req = kNone;
  const uint32_t arg = g_reqArg;
  if (r == kLock) {
    g_testWakeAt = 0;
    g_testRtc = false;
    if (arg) {  // a test lock: DEEP even with the host attached, auto back as it was after the wake frame
      g_restoreAuto = bobo::power::sifli::autoMode();
      g_restoreAutoPending = true;
      bobo::power::sifli::setAuto(true);
      bobo::power::sifli::quietFor(arg + 8);
      bobo::power::sifli::resetResidency();
    }
    enterSleep(false, false);
    if (arg) {
      if (g_reqRtc && bobo::power::armRtcWake(arg)) {
        g_testRtc = true;
        g_rtcAtLock = bobo::power::sifli::residency().wRtc;
      } else {
        g_testWakeAt = rt_tick_get() + rt_tick_from_millisecond(arg * 1000u);
      }
    }
  } else if (r == kOff) {
    powerManager.setTestWake(static_cast<uint8_t>(arg > 255 ? 255 : arg));
    enterSleep(false, true);
  } else if (r == kPwrKey) {
    char buf[24];
    snprintf(buf, sizeof(buf), "KEY:%lu", static_cast<unsigned long>(arg));
    ::power::serialCommand(buf, renderer, mappedInputManager);  // shared PWR:KEY: a simulated hold, test wake 10 s
  }
}

// ---- 超省电模式 (设置 › 显示与锁屏 › 超省电模式, SETTINGS.powerSaver) -------------------------------------------------
// Everything gives way to reading time; the front light is never touched. The shared part (power/PowerSaver.cpp,
// NetworkStartup): no Wi-Fi, 4G or background network, Bluetooth audio off. This part, on top of T1:
//   - between page turns the system sleeps DEEP, not LIGHT (hal/sifli/power_backend.cpp setSaver: T2's policy with
//     the screen kept; the keys and - when PA02 is an HPAON wake pin - the touch IRQ wake it);
//   - the HCPU runs at 48 MHz (level 1, the platform's system-sleep level) and goes to 240 MHz for kSaverBoostMs after
//     each key press / touch-down (a T0 constraint), so a page is laid out and drawn at full speed;
//   - the loop's idle wait is kSaverIdleWaitMs instead of 1 s (each wake out of DEEP costs more than one out of LIGHT);
//   - the battery is sampled every minute (power_backend).
//   - the light across DEEP: after every DEEP stretch with the light on the AW99703 is read back (HalFrontlight::
//     checkChip); a reset chip is lit again at once and DEEP is then used only while the light is off.
// The official SiFli EPD platform has no such mode (its 低功耗模式 setting is read nowhere; it goes DEEP only after the
// wallpaper sleep with the light off); these are its mechanisms applied while reading.
void saverBoost(uint32_t now) {
  if (!g_saverBoost) g_saverBoost.emplace("saver page", Tier::T0_Active);  // raises the HCPU to 240 MHz at once
  g_saverBoostUntil = now + kSaverBoostMs;
}

// Once per UI loop pass (not while locked).
void saverPass(uint32_t now, bool userInput) {
  namespace ps = bobo::power::sifli;
  const bool want = SETTINGS.powerSaver != 0;
  if (want != g_saverOn) {
    g_saverOn = want;
    ps::setSaver(want);
    g_saverDeepSeen = ps::residency().deepCount;
    g_saverWakesSeen = g_wakes;
    if (!want) {
      g_saverBoost.reset();
      bobo::power::setCpuLevel(3);  // back to T1's full speed
    }
    rt_kprintf("BOBO_SAVER %s\n", want ? "on" : "off");
  }
  if (!want) return;
  const bool lit = Frontlight.lighting();
  ps::saverLight(lit);
  // A DEEP stretch since the last pass: did the light keep its state across it?
  const uint32_t deeps = ps::residency().deepCount;
  if (deeps != g_saverDeepSeen) {
    g_saverDeepSeen = deeps;
    if (lit && !Frontlight.checkChip()) ps::saverLightLost();
  }
  // Full speed for the page a key, a tap or a wake asked for; 48 MHz once it is drawn.
  if (userInput || g_wakes != g_saverWakesSeen) {
    g_saverWakesSeen = g_wakes;
    saverBoost(now);
  } else if (g_saverBoost && static_cast<int32_t>(now - g_saverBoostUntil) >= 0 && bobo::display::sifli::idle()) {
    g_saverBoost.reset();
  }
  if (!g_saverBoost && bobo::power::cpuHz() > 60000000u && bobo::display::sifli::idle() && now - g_saverCpuAt >= 500) {
    g_saverCpuAt = now;
    bobo::power::setCpuLevel(1);  // applied by rt_pm at the next idle
  }
}

// SF-INPUT (U11): on this board KEY1 is the lock key - the official firmware locks on a KEY1 short press
// (SiFli-EPD-Platform docs/content/services/power-management.md:11, src/ui/platform/epd_input.c:439-441) and the
// board's key map has KEY1 short = lock / wake. BoBo's default for 短按电源键 is 忽略 (CrossPointSettings.h:335
// shortPwrBtn = IGNORE): with it KEY1 is the shared Confirm/Power key of <bobo/input_frame.h> - released before
// 400 ms it is a Confirm click, only a hold of 400 ms locks (every lock press in the user's logs was held 759-1453
// ms). Until a board default exists in the shared settings, 忽略 acts as 锁屏 on this board;
// the stored setting is not rewritten (nothing on the card changes) and every other choice works as chosen.
uint8_t effectiveShortPwrBtn() {
  return SETTINGS.shortPwrBtn == CrossPointSettings::SHORT_PWRBTN::IGNORE ? CrossPointSettings::SHORT_PWRBTN::SLEEP
                                                                          : SETTINGS.shortPwrBtn;
}

}  // namespace

// ---- loop hooks --------------------------------------------------------------------------------------------------
namespace bobo::app_sifli {

bool powerLocked() { return g_locked; }

bool powerShortPressLocks() { return effectiveShortPwrBtn() == CrossPointSettings::SHORT_PWRBTN::SLEEP; }

LockTestStatus lockTestStatus() {
  LockTestStatus s;
  s.locked = g_locked;
  s.phase = static_cast<uint8_t>(g_gate.phase());
  s.locks = g_locks;
  s.wakes = g_wakes;
  s.wakeFrames = g_wakeFrames;
  s.lastWakeVisible = g_lastWakeVisible;
  s.ignoredLock = g_ignoredLock;
  s.ignoredWake = g_ignoredWake;
  return s;
}

bool powerLockedTick() {
  if (!g_locked) return false;
  const uint32_t now = rt_tick_get();
  uint32_t wait = 60000;
  if (g_testWakeAt) wait = g_testWakeAt > now ? g_testWakeAt - now : 0;
  in::Event e;
  bool wake = false, real = false;
  const char* src = "";
  if (in::poll(e, wait)) {
    do {
      if (e.kind == in::Kind::Key && e.code == in::BTN_POWER && e.action == in::Action::Press &&
          !(e.flags & in::kDerived)) {
        // SF-INPUT (U12): a press made while a key lock was being prepared (the second of a double press) is queued
        // behind it - it does not undo the lock the moment it is armed.
        if (!g_gate.wakes(e.tMs)) {
          ++g_ignoredLock;
          rt_kprintf("BOBO_PWR power press t=%lu ignored: made while the lock was prepared (armed at %lu)\n",
                     static_cast<unsigned long>(e.tMs), static_cast<unsigned long>(g_gate.armedAt()));
          continue;
        }
        wake = true;
        real = !(e.flags & in::kInjected);
        src = real ? "key" : "key(injected)";
        break;
      }
      if (e.kind == in::Kind::Usb) in::dispatch(e);  // the plug state stays current; other keys stay locked
    } while (in::poll(e, 0));
  }
  if (!wake && g_testWakeAt && rt_tick_get() >= g_testWakeAt) {
    e = in::Event{};
    e.kind = in::Kind::Key;
    e.code = in::BTN_POWER;
    e.action = in::Action::Press;
    e.flags = in::kInjected;
    e.tMs = rt_tick_get();
    wake = true;
    src = "test-timer";
  }
  if (!wake && g_testRtc && bobo::power::sifli::residency().wRtc > g_rtcAtLock) {
    e = in::Event{};
    e.kind = in::Kind::Key;
    e.code = in::BTN_POWER;
    e.action = in::Action::Press;
    e.flags = in::kInjected;
    e.tMs = rt_tick_get();
    wake = true;
    src = "rtc";
  }
  if (wake) {
    g_testWakeAt = 0;
    g_testRtc = false;
    wakeUp(e, real, src);
  }
  return true;
}

bool powerBeforeActivity(bool userInput) {
  const uint32_t now = bobo::os::now_ms();
  if (!g_loopBegun) {
    g_loopBegun = true;
    g_allowSleepAt = now + 2000;  // setup(): allowSleepAt = millis() + 2000
    g_lastActivity = now;
    g_lastInputAt = now;
    if (in::isPressed(in::BTN_POWER)) g_wakePowerReleasePending = true;
  }
  reportWakeFrame();
  handleRequest();
  if (g_locked) return false;
  // main.cpp loop(): user input resets the inactivity timer, and so do the shared holds (bobo-firmware
  // app/SharedApp.h awakeHold): local media playing (SF-AUDIO), and - for at most 60 min after the last input,
  // without a limit on USB power - a page that prevents the auto-sleep, the website's setup session, a 微信读书
  // download. A running 番茄钟 phase holds auto-sleep off inside serviceLoopSleep (ESP32's condition).
  if (userInput) g_lastInputAt = now;
  if (userInput || bobo::app::awakeHold(now - g_lastInputAt).keep) g_lastActivity = now;
  saverPass(now, userInput);  // 超省电模式

  // SF-INPUT (U11/U12, app/power_gate.h): a power press that started before the wake frame was on the glass (the
  // user pressed again because nothing showed yet) is the wake's: its release is swallowed, its hold counts for
  // nothing. Once the wake is shown the key acts at once (no fixed 2 s after every wake).
  // v1806: one LockGate::pass() - the end of the wake opens the key also when a new press is held on that pass
  // (v1436 s2: bobo_lockt T=300 ignored 3/3, see power_gate.h).
  const uint32_t pressT = now - static_cast<uint32_t>(in::getPowerButtonHeldTime());
  const auto gate = g_gate.pass(now, in::wasPressed(in::BTN_POWER), pressT, in::isPressed(in::BTN_POWER));
  if (gate.swallow) {
    g_wakePowerReleasePending = true;
    ++g_ignoredWake;
    rt_kprintf("BOBO_PWR power press t=%lu ignored: made during the wake (before its frame was shown + %lu ms)\n",
               static_cast<unsigned long>(pressT), static_cast<unsigned long>(LockGate::kSettleMs));
  }
  if (gate.holdWindow) g_allowSleepAt = now + 100;
  if (gate.openWindow && static_cast<long>(g_allowSleepAt - now) > 0) g_allowSleepAt = now;

  // Sleep: the wake / power-on release, the screenshot chord, auto-sleep, the power key, the home key and
  // FORCE_REFRESH refresh, the USB repaint - the shared power::serviceLoopSleep (feature/port 59951ae5, SF-PWR P3,
  // exception E3), as ESP32's loop() calls it. enterSleep() returns after the wake (the lock keeps RAM).
  // SF-INPUT (U11): serviceLoopSleep reads the lock threshold from the setting (getPowerButtonDuration: 10 ms for
  // 锁屏, 400 for anything else) - it sees this board's effective value for the pass, the stored one comes back after.
  const uint8_t storedShortPwrBtn = SETTINGS.shortPwrBtn;
  SETTINGS.shortPwrBtn = effectiveShortPwrBtn();
  const bool go = ::power::serviceLoopSleep({g_lastActivity, g_allowSleepAt, g_wakePowerReleasePending}, renderer,
                                            mappedInputManager,
                                            [](bool fromTimeout, bool powerOff) { enterSleep(fromTimeout, powerOff); },
                                            [] { toggleFrontlight(); });
  SETTINGS.shortPwrBtn = storedShortPwrBtn;
  return go;
}

void powerNoteActivity() { g_lastActivity = bobo::os::now_ms(); }

uint32_t powerIdleWait(uint32_t waitMs) {
  // 超省电模式: fewer wakes out of DEEP - but every 2 s while it is not known whether a tap wakes DEEP (power_backend
  // saverProbing: a tap the SoC slept through is then handled at the next wake, at most 2 s late, once).
  const uint32_t idleWait = !g_saverOn                               ? g_idleWaitMs
                            : bobo::power::sifli::saverProbing() ? kSaverProbeWaitMs
                                                                 : kSaverIdleWaitMs;
  if (waitMs < 50 || idleWait <= waitMs) return waitMs;
  if (bobo::os::now_ms() - g_lastActivity < HalPowerManager::IDLE_POWER_SAVING_MS) return waitMs;
  if (!bobo::display::sifli::idle() || bobo::display::sifli::settlePending()) return waitMs;
  return idleWait;
}

void powerNoteEdge(const in::Event& e) {
  // 超省电模式: a key press or a touch-down raises the HCPU before the page is handled (the pass that sees it as
  // input comes after the panel start this edge triggers).
  if (g_saverOn && (e.action == in::Action::Press || e.action == in::Action::Down) && !(e.flags & in::kInjected))
    saverBoost(bobo::os::now_ms());
  if (e.kind != in::Kind::Key || e.action != in::Action::Press || (e.flags & in::kInjected)) return;
  const uint32_t kw = bobo::power::sifli::lastKeyWakeTick();
  if (kw && e.tMs >= kw && e.tMs - kw < 500)
    rt_kprintf("BOBO_KEYWAKE code=%u pm_exit->press_event=%lu ms (KEY1 wake from LIGHT/DEEP, then debounce + ADC)\n",
               e.code, static_cast<unsigned long>(e.tMs - kw));
}

}  // namespace bobo::app_sifli

// ---- HalPowerManager ---------------------------------------------------------------------------------------------
void HalPowerManager::begin() { bobo::power::sifli::start(); }
void HalPowerManager::update() {}
// ESP32 lowers the CPU to 80 MHz here; on SiFli the idle cost is in rt_pm sleep between passes, the HCPU stays at
// 240 MHz while awake (the run-mode switch re-clocks PSRAM/flash; it is used for T2 only, as the platform does).
void HalPowerManager::setPowerSaving(bool enabled) { lowPower = enabled; }

void HalPowerManager::startDeepSleep(bobo::input::Device&, Shutdown kind) {
  if (kind == Shutdown::Off) {
    if (testWakeSeconds) bobo::power::armRtcWake(testWakeSeconds);
    testWakeSeconds = 0;
    bobo::power::enterTier(Tier::T3_Off);  // does not return when it works
    LOG_ERR("PWR", "power-off failed: staying on");
    bobo::storage::begin();
    display.begin(true);
    bobo::app_sifli::forceFullNextRefresh();
    activityManager.goHome(true);
    return;
  }
  bobo::power::enterTier(Tier::T2_Locked);
  g_locked = true;
  g_lockedAt = rt_tick_get();
  g_gate.armed(bobo::os::now_ms());  // SF-INPUT: from here a new power press wakes
  ++g_locks;
  if (testWakeSeconds) {  // PWR:KEY:<ms> (power/Power.cpp): the lock wakes again by itself
    g_testWakeAt = rt_tick_get() + rt_tick_from_millisecond(testWakeSeconds * 1000u);
    testWakeSeconds = 0;
  }
}

uint16_t HalPowerManager::getBatteryPercentage() const {
  auto b = bobo::power::battery();
  for (int i = 0; i < 25 && b.pct < 0 && bobo::power::sifli::started(); ++i) {  // first sample (boot only)
    bobo::os::sleep_ms(20);
    b = bobo::power::battery();
  }
  return b.pct < 0 ? 0 : static_cast<uint16_t>(b.pct);
}
bool HalPowerManager::isCharging() const { return bobo::power::battery().charging; }
uint16_t HalPowerManager::batteryMillivolts() const { return bobo::power::battery().mv; }
int16_t HalPowerManager::batteryCurrentMa() const { return 0; }  // no gauge on this board
int16_t HalPowerManager::batteryAverageMa() const { return 0; }
const char* HalPowerManager::resetReason() { return bobo::power::resetReasonName(bobo::power::resetReason()); }

// ---- BatteryMonitor (shim/m6/BatteryMonitor.h): the same readings ------------------------------------------------
uint16_t BatteryMonitor::readPercentage() const { return powerManager.getBatteryPercentage(); }
bool BatteryMonitor::readPercentageChecked(uint16_t& out) const {
  const auto b = bobo::power::battery();
  if (b.pct < 0) return false;
  out = static_cast<uint16_t>(b.pct);
  return true;
}
BatteryMonitor::Status BatteryMonitor::readStatus() const {
  const auto b = bobo::power::battery();
  Status s;
  s.supported = true;
  s.percentageKnown = b.pct >= 0;
  s.millivoltsKnown = b.mv != 0;
  s.chargingKnown = s.externalPowerKnown = true;
  s.percentage = b.pct < 0 ? 0 : static_cast<uint16_t>(b.pct);
  s.millivolts = b.mv;
  s.charging = b.charging;
  s.externalPower = b.usb;
  return s;
}
uint16_t BatteryMonitor::readMillivolts() const { return bobo::power::battery().mv; }
double BatteryMonitor::readVolts() const { return bobo::power::battery().mv / 1000.0; }
bool BatteryMonitor::readGaugeSample(uint16_t&, int16_t&) const { return false; }
bool BatteryMonitor::isCharging() const { return bobo::power::battery().charging; }
bool BatteryMonitor::isExternalPowerPresent(bool* known) const {
  if (known) *known = true;
  return bobo::power::battery().usb;
}
uint16_t BatteryMonitor::percentageFromMillivolts(uint16_t mv) {
  // Coarse 1S Li-ion map in 10 % notches (the ESP32 helper's contract); the live value uses the SDK curves.
  static const uint16_t kNotch[] = {3300, 3600, 3680, 3740, 3780, 3820, 3870, 3930, 4000, 4080, 4150};
  if (!mv) return 0;
  uint16_t p = 0;
  for (uint16_t i = 0; i < 11; ++i)
    if (mv >= kNotch[i]) p = static_cast<uint16_t>(i * 10);
  return p;
}
uint16_t BatteryMonitor::percentageFromMillivolts(uint16_t mv, uint16_t) { return percentageFromMillivolts(mv); }

// ---- HalCharger.h (lib/hal): no I2C charger on this board (its STAT pin is read by the battery sampler) ----------
namespace charger {
bool begin() { return false; }
void service(uint16_t, int16_t) {}
bool read(Status&) { return false; }
bool setOtg(bool) { return false; }
const Status& atBoot() {
  static const Status s{};
  return s;
}
const char* statName(uint8_t) { return "none"; }
}  // namespace charger

// ---- esp_sleep.h shim --------------------------------------------------------------------------------------------
esp_sleep_wakeup_cause_t esp_sleep_get_wakeup_cause() {
  if (bobo::power::resetReason() != bobo::power::ResetReason::Wake) return ESP_SLEEP_WAKEUP_UNDEFINED;
  return bobo::power::sifli::wokeByRtc() ? ESP_SLEEP_WAKEUP_TIMER : ESP_SLEEP_WAKEUP_EXT0;
}
uint32_t getCpuFrequencyMhz() { return bobo::power::cpuHz() / 1000000u; }

// ---- console -----------------------------------------------------------------------------------------------------
namespace {
// Timed key presses from a thread (T1 test: the system sleeps in LIGHT until the thread's timer wakes it).
struct TKey {
  uint32_t delayMs, periodMs, n;
  uint8_t code;
};
void tkeyThread(void* p) {
  TKey k = *static_cast<TKey*>(p);
  delete static_cast<TKey*>(p);
  rt_thread_mdelay(k.delayMs);
  for (uint32_t i = 0; i < k.n; ++i) {
    in::Event e;
    e.kind = in::Kind::Key;
    e.code = k.code;
    e.action = in::Action::Press;
    in::post(e);
    rt_thread_mdelay(80);
    e.action = in::Action::Release;
    e.tMs = 0;
    in::post(e);
    if (i + 1 < k.n) rt_thread_mdelay(k.periodMs > 80 ? k.periodMs - 80 : 0);
  }
}
}  // namespace

static void bobo_lock(int argc, char** argv) {
  g_reqArg = argc > 1 ? static_cast<uint32_t>(strtoul(argv[1], nullptr, 10)) : 0;
  g_reqRtc = argc > 2 && !strcmp(argv[2], "rtc");
  g_req = kLock;
  rt_kprintf("BOBO_PWR lock requested%s%s\n", g_reqArg ? ", test wake after s=" : "", g_reqArg ? argv[1] : "");
}
MSH_CMD_EXPORT(bobo_lock, lock like a power-key press: bobo_lock [wake_after_s [rtc]]);

static void bobo_off(int argc, char** argv) {
  g_reqArg = argc > 1 ? static_cast<uint32_t>(strtoul(argv[1], nullptr, 10)) : 0;
  g_req = kOff;
  rt_kprintf("BOBO_PWR power-off requested (RTC wake after %lu s, 0 = key only)\n",
             static_cast<unsigned long>(g_reqArg));
}
MSH_CMD_EXPORT(bobo_off, power off like a 3 s power-key hold: bobo_off [rtc_wake_s]);

static void bobo_pkey(int argc, char** argv) {
  g_reqArg = argc > 1 ? static_cast<uint32_t>(strtoul(argv[1], nullptr, 10)) : 600;
  g_req = kPwrKey;
}
MSH_CMD_EXPORT(bobo_pkey, simulated power-key hold through power::pollKey: bobo_pkey <ms>);

static void bobo_tkey(int argc, char** argv) {
  if (argc < 3) {
    rt_kprintf("usage: bobo_tkey <delay_ms> <up|down|power> [n] [period_ms]\n");
    return;
  }
  auto* k = new TKey{static_cast<uint32_t>(strtoul(argv[1], nullptr, 10)), 3000u, 1u, in::BTN_DOWN};
  k->code = !strcmp(argv[2], "up") ? in::BTN_UP : !strcmp(argv[2], "power") ? in::BTN_POWER : in::BTN_DOWN;
  if (argc > 3) k->n = static_cast<uint32_t>(strtoul(argv[3], nullptr, 10));
  if (argc > 4) k->periodMs = static_cast<uint32_t>(strtoul(argv[4], nullptr, 10));
  rt_thread_t th = rt_thread_create("bobo_tk", tkeyThread, k, 2048, 12, 10);
  if (th)
    rt_thread_startup(th);
  else
    delete k;
}
MSH_CMD_EXPORT(bobo_tkey, timed injected keys (T1 wake test): bobo_tkey <delay_ms> <up|down|power> [n] [period_ms]);

// T1 measurement in one console line: automatic sleep on, console hold off, residency cleared, then n page keys
// (down, up, down ... so an even n ends on the page it started from), `period` ms apart, from a thread; then the
// residency and the previous automatic-sleep state back. The BOBO_LAT / BOBO_AA lines of each turn are the latency.
namespace {
struct T1Run {
  uint32_t n, periodMs;
};
void t1Thread(void* p) {
  const T1Run r = *static_cast<T1Run*>(p);
  delete static_cast<T1Run*>(p);
  const uint8_t wasAuto = bobo::power::sifli::autoMode();
  bobo::power::sifli::quietFor(r.n * r.periodMs / 1000u + 6u);
  bobo::power::sifli::setAuto(true);
  bobo::power::sifli::resetResidency();
  rt_kprintf("BOBO_T1 start n=%lu period=%lu ms (auto was %d)\n", static_cast<unsigned long>(r.n),
             static_cast<unsigned long>(r.periodMs), static_cast<unsigned>(wasAuto));
  for (uint32_t i = 0; i < r.n; ++i) {
    rt_thread_mdelay(r.periodMs > 80 ? r.periodMs - 80 : r.periodMs);
    in::Event e;
    e.kind = in::Kind::Key;
    e.code = (i & 1) ? in::BTN_UP : in::BTN_DOWN;
    e.action = in::Action::Press;
    in::post(e);
    rt_thread_mdelay(80);
    e.action = in::Action::Release;
    e.tMs = 0;
    in::post(e);
  }
  rt_thread_mdelay(2500);
  bobo::power::sifli::printStat();
  bobo::power::sifli::quietFor(0);
  bobo::power::sifli::setAutoMode(wasAuto);
  rt_kprintf("BOBO_T1 done (auto back to %u)\n", static_cast<unsigned>(wasAuto));
}
}  // namespace

static void bobo_t1(int argc, char** argv) {
  auto* r = new T1Run{argc > 1 ? static_cast<uint32_t>(strtoul(argv[1], nullptr, 10)) : 12u,
                      argc > 2 ? static_cast<uint32_t>(strtoul(argv[2], nullptr, 10)) : 3000u};
  rt_thread_t th = rt_thread_create("bobo_t1", t1Thread, r, 2048, 12, 10);
  if (th)
    rt_thread_startup(th);
  else
    delete r;
}
MSH_CMD_EXPORT(bobo_t1, T1 test: bobo_t1 [n=12] [period_ms=3000] - n alternating page keys with rt_pm sleep on);

static void bobo_idle(int argc, char** argv) {
  if (argc > 1) g_idleWaitMs = static_cast<uint32_t>(strtoul(argv[1], nullptr, 10));
  rt_kprintf("BOBO_PWR idle wait=%lu ms locked=%d locks=%lu wakes=%lu last_lock_prep=%lu ms gate=%u "
             "ignored_lock_presses=%lu ignored_wake_presses=%lu short_pwr_btn=%u effective=%u\n",
             static_cast<unsigned long>(g_idleWaitMs), g_locked ? 1 : 0, static_cast<unsigned long>(g_locks),
             static_cast<unsigned long>(g_wakes), static_cast<unsigned long>(g_lockPrepMs),
             static_cast<unsigned>(g_gate.phase()), static_cast<unsigned long>(g_ignoredLock),
             static_cast<unsigned long>(g_ignoredWake), static_cast<unsigned>(SETTINGS.shortPwrBtn),
             static_cast<unsigned>(effectiveShortPwrBtn()));
}
MSH_CMD_EXPORT(bobo_idle, loop wait past 3 s idle: bobo_idle [ms]);
