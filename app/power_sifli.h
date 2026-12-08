// bobo-sifli SF-PWR: the power part of BoBo's SiFli entry (app/power_sifli.cpp) - what src/main.cpp's loop() does
// for sleep on ESP32 (wake-press swallow, auto-sleep timeout, power key via power::pollKey, FORCE_REFRESH, USB
// plug repaint) and enterDeepSleep(), with SiFli's tiers underneath: T1 automatic LIGHT sleep between passes, the
// lock = T2 (DEEP, RAM kept, resumes where the user was), power-off = T3 (hibernate, KEY1/RTC wake).
#pragma once

#include <bobo/input.h>

#include <cstdint>

namespace bobo::app_sifli {
// T2: the loop waits here for the wake key (and the test hooks) instead of running a pass. true = handled.
bool powerLockedTick();
bool powerLocked();
// SF-INPUT (U11): KEY1's short press locks on this board (短按电源键 锁屏, or 忽略 = the board default 锁屏).
bool powerShortPressLocks();
// SF-INPUT: the lock's state for the on-board self-test (app/lock_selftest_sifli.cpp, bobo_lockt).
struct LockTestStatus {
  bool locked = false;
  uint8_t phase = 0;  // app/power_gate.h LockGate::Phase: 0 awake, 1 locking, 2 locked, 3 waking
  uint32_t locks = 0, wakes = 0, wakeFrames = 0, lastWakeVisible = 0, ignoredLock = 0, ignoredWake = 0;
};
LockTestStatus lockTestStatus();
// main.cpp loop() before activityManager.loop(): false ends this pass (ESP32's `return`).
bool powerBeforeActivity(bool userInput);
// Background activity that keeps the device awake as input does (main.cpp: lastActivityTime = millis(), e.g. while
// the capsule-ask popup is up): restarts the auto-sleep timeout.
void powerNoteActivity();
// The loop's wait for input: past 3 s without activity it grows (the system sleeps in LIGHT meanwhile).
uint32_t powerIdleWait(uint32_t waitMs);
// A raw input edge the loop dispatched (key wake latency: PM exit -> key event).
void powerNoteEdge(const input::Event& e);
}  // namespace bobo::app_sifli
