// SF-INPUT host test: app/power_gate.h (which power-key presses the SiFli RAM-keeping lock acts on).
// Includes a replay of the user's own sequence (board log 02-passive.log, 11-22 23:29, ticks in ms).
#include <cstdio>

#include "power_gate.h"

using bobo::app_sifli::LockGate;

namespace {
int g_fail = 0;
#define CHECK(c)                                                 \
  do {                                                           \
    if (!(c)) {                                                  \
      std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
      ++g_fail;                                                  \
    }                                                            \
  } while (0)
}  // namespace

int main() {
  std::printf("[1] key lock: a press made while the lock is prepared does not wake it (U12)\n");
  {
    LockGate g;
    g.beginLock(1000, true);
    CHECK(g.phase() == LockGate::Phase::Locking);
    CHECK(!g.wakes(1300));  // not locked yet
    g.armed(2660);
    CHECK(!g.wakes(1300));  // the second press of a double press, queued during the 1.66 s preparation
    CHECK(!g.wakes(2659));
    CHECK(g.wakes(2660));
    CHECK(g.wakes(5000));
  }
  std::printf("[2] auto-sleep lock: a press during the preparation wakes it once armed (the user is back)\n");
  {
    LockGate g;
    g.beginLock(1000, false);
    g.armed(2600);
    CHECK(g.wakes(1500));
    CHECK(!g.wakes(999));
  }
  std::printf("[3] wake: presses before the frame is visible (+300 ms) are the wake's\n");
  {
    LockGate g;
    g.beginLock(0, true);
    g.armed(1600);
    g.beginWake(5000);
    CHECK(g.swallows(5100));
    CHECK(!g.update(6000));
    g.wakeVisible(6200);
    CHECK(g.swallows(6200));
    CHECK(g.swallows(6499));
    CHECK(!g.swallows(6500));
    CHECK(!g.update(6499));
    CHECK(g.update(6500));
    CHECK(g.phase() == LockGate::Phase::Awake);
    CHECK(!g.swallows(6000));  // awake: nothing is swallowed any more
    CHECK(!g.wakes(7000));     // and nothing wakes (not locked)
  }
  std::printf("[4] no wake-frame report: counted as shown after 5 s\n");
  {
    LockGate g;
    g.beginWake(10000);
    CHECK(!g.update(14999));
    CHECK(!g.update(15000));  // visible now, settle running
    CHECK(g.swallows(15200));
    CHECK(g.update(15300));
  }
  std::printf("[5] only the first visible report counts; tick wrap\n");
  {
    LockGate g;
    g.beginWake(0xFFFFFF00u);
    g.wakeVisible(0xFFFFFFF0u);
    g.wakeVisible(0x00000400u);
    CHECK(g.swallows(0x00000010u));               // 0x20 + 0x10 after visible: inside the settle
    CHECK(!g.swallows(0xFFFFFFF0u + 300u));        // wraps to 0x11C
    CHECK(g.update(0xFFFFFFF0u + 300u));
  }
  std::printf("[6] replay: the user's lock / wake / lock / wake / power-off of 23:29 (02-passive.log)\n");
  {
    // Before (v1214): 2613580 release -> lock; armed 2615242; press 2615630 (DEEP wake, key_pm_exit 21 ms) wakes at
    // 2615651, wake frame visible 2618237 (press->visible 2586); a press from ~2616798 is released at 2618251 ->
    // locked again; a press at 2618285 (queued during that preparation) woke it 1 ms after arming (2619910); the
    // user then held the key 3 s -> power off.
    LockGate g;
    g.beginLock(2613580, true);
    g.armed(2615242);
    CHECK(g.wakes(2615630));  // the user's wake press: wakes
    g.beginWake(2615651);
    // the press that relocked the device: now the wake's (frame not on the glass yet)
    CHECK(g.swallows(2616798));
    g.update(2617000);
    g.wakeVisible(2618237);
    // the press queued 34 ms after that release: also the wake's (visible + 300 = 2618537)
    CHECK(g.swallows(2618285));
    CHECK(g.update(2618537));
    // the 3 s hold that powered the device off began at ~2625869: acts normally
    CHECK(!g.swallows(2625869));
    std::printf("  with the gate: lock -> wake -> two presses swallowed -> the 3 s hold still powers off\n");
  }
  std::printf("[7] board s2 (v1436, bobo_lockt T=300 #1, s2-05-keys.log): a press right after the settle locks\n");
  {
    // wake press 35533 (wake 35537), frame visible 36265 (settle ends 36565), the frame's own pass 36277; the UI loop
    // then idle until the next press: down t=36583 (first pass that sees it), up 36703.
    LockGate old;  // what v1436's caller did: update()'s one-shot, acted on only with the key up
    old.beginLock(32557, true);
    old.armed(34310);
    old.beginWake(35537);
    old.wakeVisible(36265);
    CHECK(!old.update(36277));
    CHECK(old.update(36583));   // spent on the pass where the new press is down -> the 2 s window stayed
    CHECK(!old.update(36703));  // ... and nothing opens it again: the release at 36703 < 35537 + 2000 did nothing
    LockGate g;
    g.beginLock(32557, true);
    g.armed(34310);
    g.beginWake(35537);
    g.wakeVisible(36265);
    auto p = g.pass(36277, false, 36277, false);
    CHECK(!p.swallow && !p.holdWindow && !p.openWindow);
    p = g.pass(36583, true, 36583, true);  // the new press, held
    CHECK(!p.swallow);
    CHECK(p.openWindow);  // allowSleepAt = now: its release locks
    CHECK(g.phase() == LockGate::Phase::Awake);
    p = g.pass(36703, false, 36703, false);
    CHECK(!p.swallow && !p.openWindow);
  }
  std::printf("[8] a press made inside the settle, first seen after it: still the wake's; the key opens on its release\n");
  {
    LockGate g;
    g.beginWake(10000);
    g.wakeVisible(10700);  // settle ends 11000
    auto p = g.pass(11030, true, 10950, true);
    CHECK(p.swallow);
    CHECK(p.holdWindow);
    CHECK(!p.openWindow);
    p = g.pass(11060, false, 11060, true);
    CHECK(!p.swallow && p.holdWindow && !p.openWindow);
    p = g.pass(11090, false, 11090, false);  // released (serviceLoopSleep swallows that release)
    CHECK(!p.holdWindow);
    CHECK(p.openWindow);
    p = g.pass(11500, true, 11500, true);  // the next press acts
    CHECK(!p.swallow && !p.openWindow && !p.holdWindow);
  }
  std::printf("[9] presses before the frame and inside the settle are swallowed; the wake press itself still held opens\n");
  {
    LockGate g;
    g.beginWake(0);
    auto p = g.pass(200, true, 150, true);  // frame not shown yet
    CHECK(p.swallow && p.holdWindow);
    p = g.pass(400, false, 400, false);
    CHECK(!p.holdWindow && !p.openWindow);  // still waking
    g.wakeVisible(800);
    p = g.pass(900, true, 900, true);  // inside the settle
    CHECK(p.swallow);
    p = g.pass(1000, false, 1000, false);
    CHECK(!p.openWindow);
    p = g.pass(1100, false, 1100, true);  // settle over; a key down that is not a swallowed press (the wake press
    CHECK(p.openWindow);                  // held on: serviceLoopSleep's powerReleasedSinceWake keeps it inert)
    p = g.pass(1200, false, 1200, false);
    CHECK(!p.openWindow);  // once
    g.beginLock(5000, true);
    p = g.pass(5100, true, 5100, true);
    CHECK(!p.swallow && !p.openWindow);  // locking: pass() does nothing (the lock path owns the key)
  }
  std::printf("%s (%d failures)\n", g_fail ? "FAILED" : "PASSED", g_fail);
  return g_fail ? 1 : 0;
}
