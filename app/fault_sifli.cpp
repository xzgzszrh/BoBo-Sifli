// bobo-sifli SF-M6: a crash restarts the device, as an ESP32 panic does, instead of leaving the panel frozen in the
// SDK's fault loop. Asserts: the SDK prints its full dump first, then our hook reboots. Hard / memory / bus /
// usage faults: the hook runs before the SDK's dump, so it prints the exception frame words itself (raw, with the
// stacked pc / lr for addr2line), then reboots. The A/B bootloader starts the same (valid) slot again.
// Development builds can turn it off from the console: bobo_fault keep.
#include <bobo/power.h>
#include <finsh.h>
#include <rthw.h>
#include <rtthread.h>

#include <cstdint>
#include <cstring>

extern "C" void rt_hw_exception_install(rt_err_t (*exception_handle)(void* context));
extern "C" void rt_assert_set_hook(void (*hook)(const char* ex, const char* func, rt_size_t line));
// SF-GAPS: HalSystem's crash record in retained PSRAM (app/gaps/hal_system_sifli.cpp), read at the next boot.
extern "C" void bobo_sifli_panic_assert(const char* ex, const char* func, unsigned line);
extern "C" void bobo_sifli_panic_exception(const uint32_t* info, const char* thread);

namespace {
volatile bool g_keep = false;  // bobo_fault keep: stay in the SDK's fault loop (debugger / full dump)

void settleUart() {
  for (volatile uint32_t i = 0; i < 4000000u; ++i) {
  }
}

void assertHook(const char* ex, const char* func, rt_size_t line) {
  if (g_keep) return;
  rt_kprintf("BOBO_FAULT assert (%s) at %s:%u - restarting\n", ex ? ex : "", func ? func : "?",
             static_cast<unsigned>(line));
  settleUart();
  bobo_sifli_panic_assert(ex, func, static_cast<unsigned>(line));
  bobo::power::noteRestart(bobo::power::ResetReason::Panic);  // SF-PWR: resetReason() after the reboot
  rt_hw_cpu_reset();
}

rt_err_t exceptionHook(void* context) {
  if (g_keep) return -RT_ERROR;  // let the SDK print its dump and stop
  const uint32_t* w = static_cast<const uint32_t*>(context);
  // exception_info = exc_return, then the saved stack frame; the hardware-stacked part ends with lr, pc, psr.
  rt_kprintf("BOBO_FAULT exception on %s: ", rt_thread_self() ? rt_thread_self()->name : "?");
  for (int i = 0; i < 20; ++i) rt_kprintf("%08x ", static_cast<unsigned>(w[i]));
  rt_kprintf("- restarting\n");
  settleUart();
  bobo_sifli_panic_exception(w, rt_thread_self() ? rt_thread_self()->name : "?");
  bobo::power::noteRestart(bobo::power::ResetReason::Panic);  // SF-PWR: resetReason() after the reboot
  rt_hw_cpu_reset();
  return RT_EOK;
}

int installFaultHooks() {
  rt_hw_exception_install(exceptionHook);
  rt_assert_set_hook(assertHook);
  return 0;
}
INIT_APP_EXPORT(installFaultHooks);

void bobo_fault(int argc, char** argv) {
  if (argc > 1 && !strcmp(argv[1], "keep")) g_keep = true;
  if (argc > 1 && !strcmp(argv[1], "restart")) g_keep = false;
  rt_kprintf("BOBO_FAULT on a crash: %s\n", g_keep ? "keep (SDK dump, stop)" : "restart");
}
MSH_CMD_EXPORT(bobo_fault, crash policy: restart (default) or keep);
}  // namespace
