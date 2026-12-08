// bobo-sifli: `bobo_cpu [ms]` - where the HCPU's time goes over a window (default 10 s, 1..60 s), to find what keeps the
// system awake: a thread that spins (much run time) or wakes too often (many switch-ins). A scheduler hook adds the
// GTIMER time since the previous switch to the thread switched away from and counts every switch-in. GTIMER (LPTIM
// clock, ~30 us) keeps counting through LIGHT and DEEP, so the idle thread's share is idle + sleep and everything else
// is time a thread (or an interrupt it was preempted by) ran. The sleep residency of the same window (rt_pm notify,
// hal/sifli/power_backend.cpp) and the screen in front (`bobo_screen`, printed by the UI loop) go with it.
// The `bobo_audio cpu` load meter (DWT cycles) stays for audio; this one is for idle / sleep work, where the core
// clock stops and DEEP may reset the cycle counter.
#include <bobo/mem.h>
#include <bobo/power.h>
#include <finsh.h>
#include <rthw.h>
#include <rtthread.h>

#include <cstdlib>
#include <cstring>

#include "board.h"

namespace {

struct Slot {
  rt_thread_t th;
  uint64_t gt;  // GTIMER ticks while this thread was current
  uint32_t in;  // switches to this thread
};
constexpr int kSlots = 48;
Slot* g_slots = nullptr;  // PSRAM (static SRAM is short), allocated on first use
volatile uint32_t g_lastGt = 0;
volatile uint32_t g_lostGt = 0, g_lostIn = 0;  // threads that did not fit the table
volatile bool g_running = false;

Slot* slotFor(rt_thread_t th) {
  for (int i = 0; i < kSlots; ++i) {
    if (g_slots[i].th == th) return &g_slots[i];
    if (!g_slots[i].th) {
      g_slots[i].th = th;
      return &g_slots[i];
    }
  }
  return nullptr;
}

// Scheduler hook (interrupts off).
void hook(rt_thread_t from, rt_thread_t to) {
  const uint32_t now = HAL_GTIMER_READ();
  const uint32_t d = now - g_lastGt;
  g_lastGt = now;
  if (Slot* s = slotFor(from))
    s->gt += d;
  else
    g_lostGt = g_lostGt + d;
  if (Slot* s = slotFor(to))
    ++s->in;
  else
    g_lostIn = g_lostIn + 1;
}

float gtHz() {
  const float f = HAL_LPTIM_GetFreq();
  return f > 1000.0f ? f : 32768.0f;
}

bool isIdle(rt_thread_t th) { return th && !strncmp(th->name, "tidle", 5); }

void name(rt_thread_t th, char (&out)[RT_NAME_MAX + 1]) {
  memset(out, 0, sizeof(out));
  if (th) memcpy(out, th->name, RT_NAME_MAX);
}

void measure(uint32_t ms) {
  if (g_running) {
    rt_kprintf("BOBO_CPU busy: a window is already running\n");
    return;
  }
  if (!g_slots) g_slots = static_cast<Slot*>(bobo::mem::alloc(sizeof(Slot) * kSlots, bobo::mem::Psram));
  if (!g_slots) {
    rt_kprintf("BOBO_CPU no memory for the table\n");
    return;
  }
  g_running = true;
  memset(g_slots, 0, sizeof(Slot) * kSlots);
  g_lostGt = g_lostIn = 0;
  const auto r0 = bobo::power::sifli::residency();
  rt_base_t irq = rt_hw_interrupt_disable();
  const uint32_t gt0 = HAL_GTIMER_READ();
  g_lastGt = gt0;
  rt_scheduler_sethook(hook);
  rt_hw_interrupt_enable(irq);
  rt_thread_mdelay(ms);
  irq = rt_hw_interrupt_disable();
  rt_scheduler_sethook(RT_NULL);
  const uint32_t gt1 = HAL_GTIMER_READ();
  if (Slot* s = slotFor(rt_thread_self())) s->gt += gt1 - g_lastGt;  // this thread, current since the last switch
  rt_hw_interrupt_enable(irq);
  const auto r1 = bobo::power::sifli::residency();

  const float hz = gtHz();
  const double totalMs = (gt1 - gt0) * 1000.0 / hz;
  const double secs = totalMs / 1000.0;
  uint64_t idleGt = 0;
  uint32_t busyIn = 0;
  for (int i = 0; i < kSlots && g_slots[i].th; ++i) {
    if (isIdle(g_slots[i].th))
      idleGt += g_slots[i].gt;
    else if (g_slots[i].th != rt_thread_self())
      busyIn += g_slots[i].in;
  }
  const double idleMs = idleGt * 1000.0 / hz;
  const double busyPct = totalMs > 0 ? 100.0 * (totalMs - idleMs) / totalMs : 0;
  rt_kprintf("BOBO_CPU window %lu ms: busy %lu.%02lu%% (threads + interrupts), wakes %lu (%lu.%lu/s) cpu %lu MHz\n",
             static_cast<unsigned long>(totalMs), static_cast<unsigned long>(busyPct),
             static_cast<unsigned long>(busyPct * 100) % 100, static_cast<unsigned long>(busyIn),
             static_cast<unsigned long>(busyIn / secs), static_cast<unsigned long>(busyIn * 10 / secs) % 10,
             static_cast<unsigned long>(bobo::power::cpuHz() / 1000000u));
  const uint32_t lightMs = r1.lightMs - r0.lightMs, deepMs = r1.deepMs - r0.deepMs;
  rt_kprintf("BOBO_CPU sleep: light %lu ms (n=%lu) deep %lu ms (n=%lu) = %lu%% | wakes key=%lu rtc=%lu lptim=%lu gpio=%lu "
             "other=%lu\n",
             static_cast<unsigned long>(lightMs), static_cast<unsigned long>(r1.lightCount - r0.lightCount),
             static_cast<unsigned long>(deepMs), static_cast<unsigned long>(r1.deepCount - r0.deepCount),
             static_cast<unsigned long>(totalMs > 0 ? (lightMs + deepMs) * 100.0 / totalMs : 0),
             static_cast<unsigned long>(r1.wKey - r0.wKey), static_cast<unsigned long>(r1.wRtc - r0.wRtc),
             static_cast<unsigned long>(r1.wLptim - r0.wLptim), static_cast<unsigned long>(r1.wGpio - r0.wGpio),
             static_cast<unsigned long>(r1.wOther - r0.wOther));
  // Every thread that ran, busiest first: run time, share of the window, switch-ins (per second).
  for (;;) {
    int best = -1;
    for (int i = 0; i < kSlots && g_slots[i].th; ++i)
      if ((g_slots[i].gt || g_slots[i].in) && (best < 0 || g_slots[i].gt > g_slots[best].gt)) best = i;
    if (best < 0) break;
    char n[RT_NAME_MAX + 1];
    name(g_slots[best].th, n);
    const double runMs = g_slots[best].gt * 1000.0 / hz;
    const double pct = totalMs > 0 ? 100.0 * runMs / totalMs : 0;
    rt_kprintf("BOBO_CPU   %-8s %7lu.%lu ms %3lu.%02lu%%  in %6lu (%lu.%lu/s) prio %u%s\n", n,
               static_cast<unsigned long>(runMs), static_cast<unsigned long>(runMs * 10) % 10,
               static_cast<unsigned long>(pct), static_cast<unsigned long>(pct * 100) % 100,
               static_cast<unsigned long>(g_slots[best].in), static_cast<unsigned long>(g_slots[best].in / secs),
               static_cast<unsigned long>(g_slots[best].in * 10 / secs) % 10,
               static_cast<unsigned>(g_slots[best].th->current_priority),
               isIdle(g_slots[best].th) ? " (idle + sleep)" : g_slots[best].th == rt_thread_self() ? " (this console)" : "");
    g_slots[best].gt = 0;
    g_slots[best].in = 0;
  }
  if (g_lostGt || g_lostIn)
    rt_kprintf("BOBO_CPU   (threads beyond the table: %lu ticks, %lu switch-ins)\n", static_cast<unsigned long>(g_lostGt),
               static_cast<unsigned long>(g_lostIn));
  g_running = false;
}

}  // namespace

static void bobo_cpu(int argc, char** argv) {
  uint32_t ms = argc > 1 ? static_cast<uint32_t>(strtoul(argv[1], nullptr, 10)) : 10000;
  if (ms < 1000) ms = 1000;
  if (ms > 60000) ms = 60000;
  measure(ms);
}
MSH_CMD_EXPORT(bobo_cpu, where the CPU time goes: per-thread run time and wakes + sleep residency: bobo_cpu [ms]);
