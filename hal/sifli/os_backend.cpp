// bobo-hal SiFli backend: the out-of-line parts of <bobo/os.h> (see bobo_backend/os.h).
#include <bobo/mem.h>
#include <bobo/os.h>
#include <rthw.h>

#include <cstring>

#include "board.h"

namespace bobo::os::sifli_detail {

uint64_t nowUs() {
  // 1 ms tick + the SysTick down-counter inside the current tick.
  for (;;) {
    const rt_tick_t t0 = rt_tick_get();
    const uint32_t load = SysTick->LOAD + 1u;
    const uint32_t val = SysTick->VAL;
    if (rt_tick_get() != t0) continue;
    const uint64_t perTick = 1000000u / RT_TICK_PER_SECOND;
    return static_cast<uint64_t>(t0) * perTick + static_cast<uint64_t>(load - val) * perTick / load;
  }
}

uint8_t rtPriority(uint8_t p, Core core) {
  // BoBo's scale (bigger = more urgent; SF-AUDIO A3: kPriorityUi 1 < kPriorityAudioFeed 4 < kPriorityAudioIo 10, the
  // order is the contract and the UI loop runs at kPriorityUi's level) -> RT-Thread (0 most urgent .. 31 idle).
  //   kPriorityUi (1)            RT 10 = RT_MAIN_THREAD_PRIORITY: BoBo's UI loop and the render task, where the UI
  //                              loop has always run among the SDK's threads
  //   2..3                       RT 9
  //   kPriorityAudioFeed (4..9)  RT 8   (local_media, the Bluetooth service)
  //   kPriorityAudioIo (10+)     RT 7   (voice_rx / voice_tx)
  //   0                          RT 26
  // One core: a Core::Background task at the UI's priority or below (BoBo's network / sync / store workers) runs at
  // RT 25, below the UI loop - on ESP32 it would run on the other core and never take the UI's CPU. Before A3 every
  // BoBo task was below the UI loop (26 - p: voice_rx/tx at RT 16), and SF-AUDIO saw a 166 ms page render drop audio.
  if (p == 0) return 26;
  if (p <= kPriorityUi) return core == Core::Background ? 25 : RT_MAIN_THREAD_PRIORITY;
  if (p < kPriorityAudioFeed) return RT_MAIN_THREAD_PRIORITY - 1;
  if (p < kPriorityAudioIo) return RT_MAIN_THREAD_PRIORITY - 2;
  return RT_MAIN_THREAD_PRIORITY - 3;
}

// ---- SF-AUDIO A5 ---------------------------------------------------------------------------------------------------
namespace {
// task_suspend_self / task_suspended: the threads that parked themselves (PsramTask::finish).
constexpr int kParkSlots = 8;
rt_thread_t g_parked[kParkSlots];

void unpark(rt_thread_t t) {
  rt_base_t level = rt_hw_interrupt_disable();
  for (auto& p : g_parked)
    if (p == t) p = nullptr;
  rt_hw_interrupt_enable(level);
}
}  // namespace

// spawn_caps: the stack from bobo::mem caps memory (PSRAM), the control block from the system heap; on failure both
// are given back. A task made this way is not expected to end: its one caller, LocalPlayback's worker (local_media),
// runs for the rest of the session (as SF-AUDIO's xTaskCreatePinnedToCoreWithCaps shim before). If one did end,
// RT-Thread detaches it and its two blocks stay allocated - not freed from RT-Thread's idle-thread cleanup, which still
// reads the control block after the callback.
bool spawnCaps(const TaskSpec& spec, void (*entry)(void*), void* arg, TaskHandle* handle, uint32_t memCaps) {
  void* stack = bobo::mem::alloc(spec.stackBytes, memCaps);
  auto* tcb = static_cast<rt_thread_t>(rt_malloc(sizeof(struct rt_thread)));
  if (!stack || !tcb ||
      rt_thread_init(tcb, spec.name, entry, arg, stack, spec.stackBytes, rtPriority(spec.priority, spec.core), 10) !=
          RT_EOK) {
    bobo::mem::free(stack);
    rt_free(tcb);
    return false;
  }
  if (rt_thread_startup(tcb) != RT_EOK) {
    rt_thread_detach(tcb);
    bobo::mem::free(stack);
    rt_free(tcb);
    return false;
  }
  if (handle) *handle = tcb;
  return true;
}

// ---- R-23: background workers' stacks in PSRAM ------------------------------------------------------------------
// `bobo_heap stacks psram|sram` (app/heap_sifli.cpp) switches it at run time for a board A/B; counters there too.
bool g_workerStacksPsram = true;
uint32_t g_stacksPsram = 0;       // workers created on a PSRAM stack
uint32_t g_stacksPsramShort = 0;  // wanted PSRAM, none (or no control block): SRAM stack instead
uint32_t g_stacksSram = 0;        // every other spawn() (SRAM stack, rt_thread_create)

namespace {
// Which spawn() requests get a PSRAM stack: Core::Background at the UI's priority or below - BoBo's network / sync /
// store / planner workers (rtPriority: RT 25), the tasks that start and end all day. Not: the render task
// (ActivityManagerRender, 16 KiB, created once at boot and never freed - no fragmentation, and its timing belongs to
// the display work), audio feed / IO tasks (higher priorities: I2S/PDM paths), the touch task (Core::Any).
// Why a PSRAM stack is safe for these (11-25 review):
//  - flash writes while XIP: the NOR flash is on MPI2, PSRAM on MPI1 (rtconfig BSP_ENABLE_MPI1/2, BSP_USING_PSRAM1,
//    BSP_USING_NOR_FLASH2); programming the flash stalls MPI2 only, a stack on MPI1 stays readable;
//  - DMA from/to stack buffers: memory->peripheral starts clean the D-cache of the source (bf0_hal_dma.c
//    HAL_DMA_Start: mpu_dcache_clean; drv_spi_flash rt_nor_write_rom), SDMMC reads invalidate a PSRAM buffer
//    (drv_sdio IS_DCACHED_RAM) and take a misaligned one through the driver's SRAM cache_buf / block_dev's
//    blk_cache_buf. TLS is software AES (bobo_tls_config.h MBEDTLS_AES_ROM_TABLES), no crypto DMA on the stack;
//  - low power: PSRAM stays powered (BSP_Power_Up/BSP_IO_Power_Down leave bsp_psram_*_low_power commented out,
//    PM_STANDBY_ENABLE off); no thread runs while the HCPU sleeps; interrupts use the SRAM main stack;
//  - precedent: sd_hp (8 KiB), PsramTask (local_media), the BT service threads already run on PSRAM stacks.
bool wantsPsramStack(const TaskSpec& spec) {
  if (!g_workerStacksPsram || spec.core != Core::Background || spec.priority > kPriorityUi) return false;
  return !(spec.name && strncmp(spec.name, "ActivityManager", 15) == 0);
}
}  // namespace

// The thread is made like rt_thread_create's - control block from rt_malloc, then rt_thread_init - and then marked a
// dynamic object (the Static class bit cleared), which is all that tells the two apart: when it ends, RT-Thread's idle
// thread frees it as one of its own (idle.c: RT_KERNEL_FREE(stack_addr) - rt_free finds the owning memheap, here
// bobo_ps - and rt_object_delete(thread), rt_free of the control block), rt_thread_delete accepts it and
// taskExit/taskDelete take the delete path. Unlike spawnCaps' (static, never freed) threads, workers that end often
// leak nothing.
rt_thread_t createPsramThread(const char* name, void (*entry)(void*), void* arg, uint32_t stackBytes, uint8_t prio,
                              uint32_t tick) {
  void* stack = bobo::mem::alloc(stackBytes, bobo::mem::Psram);
  auto* tcb = static_cast<rt_thread_t>(rt_malloc(sizeof(struct rt_thread)));
  if (!stack || !tcb) {
    bobo::mem::free(stack);
    rt_free(tcb);
    ++g_stacksPsramShort;
    return nullptr;
  }
  memset(tcb, 0, sizeof(struct rt_thread));
  if (rt_thread_init(tcb, name, entry, arg, stack, stackBytes, prio, tick) != RT_EOK) {
    rt_object_detach(reinterpret_cast<rt_object_t>(tcb));
    bobo::mem::free(stack);
    rt_free(tcb);
    ++g_stacksPsramShort;
    return nullptr;
  }
  const rt_base_t level = rt_hw_interrupt_disable();
  reinterpret_cast<rt_object_t>(tcb)->type &= static_cast<rt_uint8_t>(~RT_Object_Class_Static);
  rt_hw_interrupt_enable(level);
  ++g_stacksPsram;
  return tcb;
}

rt_thread_t createWorkerPsram(const TaskSpec& spec, void (*entry)(void*), void* arg, uint8_t prio) {
  if (!wantsPsramStack(spec)) return nullptr;
  return createPsramThread(spec.name, entry, arg, spec.stackBytes, prio, 10);
}

void noteSramStack(const TaskSpec&) { ++g_stacksSram; }

void taskSuspendSelf() {
  rt_thread_t self = rt_thread_self();
  rt_base_t level = rt_hw_interrupt_disable();
  bool noted = false;
  for (auto& p : g_parked)
    if (p == self) noted = true;
  for (int i = 0; i < kParkSlots && !noted; ++i)
    if (!g_parked[i]) {
      g_parked[i] = self;
      noted = true;
    }
  rt_hw_interrupt_enable(level);
  rt_thread_suspend(self);
  rt_schedule();
}

bool taskSuspended(TaskHandle task) {
  if (!task) return false;
  rt_base_t level = rt_hw_interrupt_disable();
  bool found = false;
  for (auto& p : g_parked)
    if (p == task) found = true;
  const bool suspended = found && (task->stat & RT_THREAD_STAT_MASK) == RT_THREAD_SUSPEND;
  rt_hw_interrupt_enable(level);
  return suspended;
}

void taskExit() {
  rt_thread_t self = rt_thread_self();
  if (rt_object_is_systemobject(reinterpret_cast<rt_object_t>(self)))
    rt_thread_detach(self);
  else
    rt_thread_delete(self);
  rt_schedule();
  for (;;) rt_thread_delay(RT_TICK_PER_SECOND);
}

void taskDelete(TaskHandle task) {
  if (!task) return taskExit();
  unpark(task);  // a parked PsramTask: its control block is initialised again by the next start()
  if (rt_object_is_systemobject(reinterpret_cast<rt_object_t>(task)))
    rt_thread_detach(task);
  else
    rt_thread_delete(task);
}

uint32_t stackLowWater(TaskHandle task) {
  rt_thread_t t = task ? task : rt_thread_self();
  // rt_thread_init fills the stack with '#'; it grows down from the top.
  const auto* p = static_cast<const uint8_t*>(t->stack_addr);
  uint32_t n = 0;
  while (n < t->stack_size && p[n] == '#') ++n;
  return n;
}

// Task notifications: one counting semaphore per notified task, created on first use and kept for the
// task's life in rt_thread::user_data (BoBo tasks never use user_data otherwise).
static rt_sem_t notifySem(rt_thread_t t) {
  rt_base_t level = rt_hw_interrupt_disable();
  auto sem = reinterpret_cast<rt_sem_t>(t->user_data);
  rt_hw_interrupt_enable(level);
  if (sem) return sem;
  rt_sem_t fresh = rt_sem_create("bobo_nt", 0, RT_IPC_FLAG_FIFO);
  level = rt_hw_interrupt_disable();
  sem = reinterpret_cast<rt_sem_t>(t->user_data);
  if (!sem) {
    t->user_data = reinterpret_cast<rt_uint32_t>(fresh);
    sem = fresh;
    fresh = nullptr;
  }
  rt_hw_interrupt_enable(level);
  if (fresh) rt_sem_delete(fresh);
  return sem;
}

void notifyGive(TaskHandle task) {
  if (rt_sem_t s = notifySem(task)) rt_sem_release(s);
}

uint32_t notifyTake(bool clearOnExit, Ticks wait) {
  rt_sem_t s = notifySem(rt_thread_self());
  if (!s || rt_sem_take(s, wait) != RT_EOK) return 0;
  uint32_t count = 1;
  if (clearOnExit)
    while (rt_sem_trytake(s) == RT_EOK) ++count;
  return count;
}

bool queueSendWait(QueueHandle q, const void* item, Ticks wait) {
  const rt_tick_t t0 = rt_tick_get();
  for (;;) {
    if (rt_mq_send(q, const_cast<void*>(item), q->msg_size) == RT_EOK) return true;
    if (wait == 0) return false;
    if (wait != RT_WAITING_FOREVER && static_cast<rt_int32_t>(rt_tick_get() - t0) >= wait) return false;
    rt_thread_mdelay(2);
  }
}

}  // namespace bobo::os::sifli_detail

// C entry for BoBo's own rt_thread_create sites that start and end often (app/net/sntp_sifli.cpp): the same PSRAM
// stack and lifetime as above, nullptr when `bobo_heap stacks sram` or PSRAM is short (the caller falls back).
extern "C" rt_thread_t bobo_thread_create_psram(const char* name, void (*entry)(void*), void* arg,
                                                rt_uint32_t stackBytes, rt_uint8_t prio, rt_uint32_t tick) {
  if (!bobo::os::sifli_detail::g_workerStacksPsram) return nullptr;
  return bobo::os::sifli_detail::createPsramThread(name, entry, arg, stackBytes, prio, tick);
}
