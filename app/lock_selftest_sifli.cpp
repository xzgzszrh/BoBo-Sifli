// SF-INPUT: on-board self-test of the lock key timing (U11 / U12), no console input needed while the board sleeps
// (a console line can be lost in DEEP). Started once from the console, it runs on its own thread:
//   for each T (default 100 300 500 800 1500 ms), N rounds: awake -> lock (power press) -> wake (power press) -> wait
//   for the wake frame on the glass -> a power press T ms after it -> did it lock?
//   U12, N rounds: power press, 300 ms after its release a second press (inside the ~1.7 s lock preparation) -> does
//   the device stay locked?
// Presses are 120 ms power presses through the key decoder's scripted line (bobo::input::sifli::simulateKey: the same
// path as the physical key - decoder -> queue -> frame / lock gate). Stops at once, pressing nothing more, when a
// physical key or touch shows up (realInputCount moves). Ends awake.
//   bobo_lockt [rounds=3] [T1 T2 ...]     bobo_lockt stop
// Expected with app/power_gate.h: T < 300 (the settle after the wake frame) -> ignored (the press belongs to the wake),
// T >= 300 -> locked; U12 -> stays locked. An image without the gate ignored every T below ~2000 - press->visible.
#include <bobo/input.h>
#include <bobo/os.h>
#include <finsh.h>
#include <rtthread.h>

#include <cstdlib>
#include <cstring>

#include "power_sifli.h"

namespace {

namespace app = bobo::app_sifli;
namespace in = bobo::input;

constexpr uint32_t kPowerMv = 2985;  // KEY1 on the ladder (hal/sifli/key_ladder.h)
constexpr uint32_t kPressMs = 120;
constexpr int kMaxT = 8;

struct Plan {
  int rounds = 3;
  int nT = 5;
  uint32_t T[kMaxT] = {100, 300, 500, 800, 1500};
};

volatile bool g_running = false;
volatile bool g_stop = false;
uint32_t g_real0 = 0;
bool g_userInput = false;

uint32_t now() { return bobo::os::now_ms(); }
app::LockTestStatus st() { return app::lockTestStatus(); }

bool interrupted() {
  if (in::sifli::realInputCount() != g_real0) g_userInput = true;
  return g_userInput || g_stop;
}

template <class P>
bool waitFor(P pred, uint32_t timeoutMs) {
  const uint32_t t0 = now();
  while (!pred()) {
    if (interrupted() || now() - t0 >= timeoutMs) return false;
    rt_thread_mdelay(5);
  }
  return true;
}

bool press() {
  if (!waitFor([] { return in::sifli::keyLineIdle(); }, 3000)) return false;
  return in::sifli::simulateKey(kPowerMv, kPressMs);
}

bool isLocked() {
  const auto s = st();
  return s.locked && s.phase == 2;
}

bool lockNow() { return press() && waitFor(isLocked, 7000); }

// From locked: a press, then the wake frame on the glass. visible/pressAt: ticks.
bool wakeNow(uint32_t& visible, uint32_t& pressAt) {
  const uint32_t f0 = st().wakeFrames;
  pressAt = now();
  if (!press()) return false;
  if (!waitFor([f0] { return st().wakeFrames != f0; }, 9000)) return false;
  visible = st().lastWakeVisible;
  return true;
}

bool ensureAwake() {
  if (!st().locked) return true;
  uint32_t v = 0, p = 0;
  return wakeNow(v, p);
}

void sleepUntil(uint32_t t) {
  const int32_t d = static_cast<int32_t>(t - now());
  if (d > 0) rt_thread_mdelay(d);
}

void runner(void* arg) {
  const Plan plan = *static_cast<Plan*>(arg);
  delete static_cast<Plan*>(arg);
  g_userInput = false;
  g_real0 = in::sifli::realInputCount();
  int lockedN[kMaxT] = {}, ignoredN[kMaxT] = {}, failN[kMaxT] = {};
  int u12Locked = 0, u12Ignored = 0, u12Fail = 0;
  rt_kprintf("BOBO_LOCKT start rounds=%d T=", plan.rounds);
  for (int i = 0; i < plan.nT; ++i) rt_kprintf("%lu%s", static_cast<unsigned long>(plan.T[i]), i + 1 < plan.nT ? "," : "");
  rt_kprintf(" ms\n");
  for (int r = 0; r < plan.rounds && !interrupted(); ++r) {
    for (int i = 0; i < plan.nT && !interrupted(); ++i) {
      const uint32_t T = plan.T[i];
      uint32_t visible = 0, wakePress = 0;
      const bool ok = ensureAwake() && (rt_thread_mdelay(1500), true) && lockNow() && (rt_thread_mdelay(1200), true) &&
                      wakeNow(visible, wakePress);
      if (!ok) {
        ++failN[i];
        rt_kprintf("BOBO_LOCKT T=%lu #%d: setup failed (locked=%d phase=%u)\n", static_cast<unsigned long>(T), r + 1,
                   st().locked ? 1 : 0, st().phase);
        continue;
      }
      const uint32_t iw0 = st().ignoredWake, locks0 = st().locks;
      sleepUntil(visible + T);
      const int32_t at = static_cast<int32_t>(now() - visible);
      if (!press()) {
        ++failN[i];
        continue;
      }
      const bool locked = waitFor(isLocked, 4500);
      if (interrupted()) break;
      if (locked)
        ++lockedN[i];
      else
        ++ignoredN[i];
      rt_kprintf("BOBO_LOCKT T=%lu #%d: wake press->visible %ld ms, press at visible+%ld ms -> %s (locks +%lu, "
                 "ignored_wake +%lu)\n",
                 static_cast<unsigned long>(T), r + 1, static_cast<long>(visible - wakePress), static_cast<long>(at),
                 locked ? "LOCKED" : "ignored", static_cast<unsigned long>(st().locks - locks0),
                 static_cast<unsigned long>(st().ignoredWake - iw0));
    }
  }
  // U12: two quick presses - the second inside the lock's preparation.
  for (int r = 0; r < plan.rounds && !interrupted(); ++r) {
    if (!ensureAwake()) {
      ++u12Fail;
      continue;
    }
    rt_thread_mdelay(1500);
    const auto s0 = st();
    if (!press() || !waitFor([] { return in::sifli::keyLineIdle(); }, 2000)) {
      ++u12Fail;
      continue;
    }
    rt_thread_mdelay(300);
    if (!press()) {
      ++u12Fail;
      continue;
    }
    const bool locked = waitFor(isLocked, 7000);
    rt_thread_mdelay(2000);  // a queued press would have woken it by now
    const auto s1 = st();
    const bool stayed = locked && s1.locked && s1.wakes == s0.wakes;
    if (stayed) ++u12Locked;
    if (s1.ignoredLock != s0.ignoredLock) ++u12Ignored;
    rt_kprintf("BOBO_LOCKT U12 #%d: press, 300 ms, press -> %s (locks +%lu wakes +%lu ignored_lock_presses +%lu)\n", r + 1,
               stayed ? "stayed LOCKED" : "NOT locked / woke", static_cast<unsigned long>(s1.locks - s0.locks),
               static_cast<unsigned long>(s1.wakes - s0.wakes), static_cast<unsigned long>(s1.ignoredLock - s0.ignoredLock));
  }
  if (g_userInput) {
    rt_kprintf("BOBO_LOCKT STOPPED: a physical key or touch (nothing more is pressed)\n");
  } else {
    ensureAwake();
  }
  for (int i = 0; i < plan.nT; ++i)
    rt_kprintf("BOBO_LOCKT summary T=%lu ms after the wake frame: locked %d, ignored %d, failed %d (expected: %s)\n",
               static_cast<unsigned long>(plan.T[i]), lockedN[i], ignoredN[i], failN[i],
               plan.T[i] < 300 ? "ignored - the wake's settle" : "locked");
  rt_kprintf("BOBO_LOCKT summary U12 double press: stayed locked %d/%d, second press ignored %d, failed %d\n", u12Locked,
             plan.rounds, u12Ignored, u12Fail);
  rt_kprintf("BOBO_LOCKT done (locked=%d)\n", st().locked ? 1 : 0);
  g_running = false;
}

}  // namespace

static void bobo_lockt(int argc, char** argv) {
  if (argc > 1 && !strcmp(argv[1], "stop")) {
    g_stop = true;
    rt_kprintf("BOBO_LOCKT stop requested\n");
    return;
  }
  if (g_running) {
    rt_kprintf("BOBO_LOCKT already running\n");
    return;
  }
  auto* p = new Plan;
  if (argc > 1) p->rounds = atoi(argv[1]) > 0 ? atoi(argv[1]) : 3;
  if (argc > 2) {
    p->nT = 0;
    for (int i = 2; i < argc && p->nT < kMaxT; ++i) p->T[p->nT++] = static_cast<uint32_t>(strtoul(argv[i], nullptr, 10));
  }
  g_stop = false;
  g_running = true;
  rt_thread_t th = rt_thread_create("bobo_lt", runner, p, 4096, 11, 10);
  if (!th) {
    delete p;
    g_running = false;
    rt_kprintf("BOBO_LOCKT no thread\n");
    return;
  }
  rt_thread_startup(th);
}
MSH_CMD_EXPORT(bobo_lockt, lock key self-test: bobo_lockt [rounds=3] [T_ms ...] (default 100 300 500 800 1500) | stop);
