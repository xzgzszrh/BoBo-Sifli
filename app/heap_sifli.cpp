// bobo-sifli SF-M6: where BoBo's heap objects live on the SF32LB57 (SiFli policy, the same as
// "the ESP32 PSRAM boards' rule, threshold from their sdkconfig").
//   C++ new / new[]   >= 16 B: PSRAM first - the ESP32-S31 4.7" rule (its sdkconfig puts every malloc from 16 B
//                     in PSRAM; the same panel class as this board). Measured first with the S3's 256 B: the BoBo
//                     library screen then left SRAM with 3.6 KB (thousands of small strings/vectors), on a chip
//                     whose SRAM heap is 256 KiB in total.
//   C malloc/calloc   >= 4 KiB: PSRAM first (ArduinoJson pools, decoders' buffers; -Wl,--wrap=malloc/calloc in
//                     project-ab/SConstruct). Smaller C blocks stay in SRAM: the SDK's drivers allocate with
//                     rt_malloc, the few malloc() users among them ask for small control blocks.
// Either heap is the fallback of the other. Code that needs a particular memory keeps asking bobo::mem::alloc().
// Hooks: RT-Thread's C++ runtime routes operator new / new[] through the weak cxx_mem_allocate(); delete / free
// -> rt_free finds the owning memheap (RT_USING_MEMHEAP_AS_HEAP), realloc likewise.
#include <bobo/mem.h>
#include <finsh.h>
#include <rtthread.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "epd_memory.h"  // epd_app_psram_heap() (bobo_heap spill)

namespace {
constexpr size_t kNewPsramFrom = 16;
constexpr size_t kMallocPsramFrom = 4096;
uint32_t g_psramBlocks = 0, g_sramBlocks = 0, g_fallbacks = 0, g_mallocPsram = 0;

void* place(size_t size, size_t psramFrom) {
  void* p;
  if (size >= psramFrom) {
    p = bobo::mem::alloc(size, bobo::mem::Psram);
    if (p) {
      ++g_psramBlocks;
      return p;
    }
    ++g_fallbacks;
    return rt_malloc(size);
  }
  p = rt_malloc(size);
  if (p) {
    ++g_sramBlocks;
    return p;
  }
  ++g_fallbacks;
  return bobo::mem::alloc(size, bobo::mem::Psram);
}
}  // namespace

extern "C" void* cxx_mem_allocate(size_t size) { return place(size ? size : 1, kNewPsramFrom); }
extern "C" void cxx_mem_free(void* ptr) { rt_free(ptr); }

extern "C" void* __real_malloc(size_t size);
extern "C" void* __real_calloc(size_t n, size_t size);
extern "C" void* __wrap_malloc(size_t size) {
  if (size >= kMallocPsramFrom) {
    if (void* p = bobo::mem::alloc(size, bobo::mem::Psram)) {
      ++g_mallocPsram;
      return p;
    }
  }
  return __real_malloc(size);
}
extern "C" void* __wrap_calloc(size_t n, size_t size) {
  const size_t total = n * size;
  if (size && total / size == n && total >= kMallocPsramFrom) {
    if (void* p = bobo::mem::alloc(total, bobo::mem::Psram)) {
      memset(p, 0, total);
      ++g_mallocPsram;
      return p;
    }
  }
  return __real_calloc(n, size);
}

namespace bobo::mem::sifli_detail {
extern bool g_defaultSpansPsram;  // hal/sifli/mem_backend.cpp
}
namespace bobo::os::sifli_detail {  // hal/sifli/os_backend.cpp (R-23: background workers' stacks in PSRAM)
extern bool g_workerStacksPsram;
extern uint32_t g_stacksPsram, g_stacksPsramShort, g_stacksSram;
}  // namespace bobo::os::sifli_detail

// spill on: the PSRAM heap is linked to the system heap (SiFli's rt_memheap_add_to_sys), so rt_malloc - the SDK's
// drivers, DFS (a FAT file handle is one 4.2 KB block: RT_DFS_ELM_MAX_SECTOR_SIZE 4096), thread stacks - takes PSRAM
// once SRAM has no piece big enough, instead of failing. v1934 while reading: SRAM 7 KB free, largest piece 4 KB, so
// the reading progress could not be saved ("cannot open .../progress.bin.tmp"), the EPUB's images not opened and the
// Wi-Fi / planner tasks not started. SRAM is still tried first (memheap.c rt_malloc: the system heap, then the linked
// heaps). Off in v1935-v1939 (board A/B).
// R-23 (11-25): ON by default (BOBO_HEAP_SPILL_DEFAULT=0 builds it off; `bobo_heap spill off` at run time). Reviewed
// against the SDK paths an rt_malloc block can reach:
//  - SDMMC (TF card, Wi-Fi SDIO): a PSRAM buffer is cache-invalidated before a DMA read (drv_sdio IS_DCACHED_RAM),
//    one not 32-byte aligned goes through the driver's SRAM cache_buf (bobo_ps blocks are only RT_ALIGN_SIZE
//    aligned: memheap.c rounds to 32 B for "heap"/"psram_memheap" only) or block_dev's blk_cache_buf;
//  - every other memory->peripheral DMA: HAL_DMA_Start cleans the source range (bf0_hal_dma.c mpu_dcache_clean);
//  - flash writes run while MPI2 is busy; PSRAM is MPI1;
//  - PSRAM is never powered down (no PM_STANDBY, bsp_psram_enter_low_power commented out in bsp_power.c), and the
//    pool is L2-retained (epd_memory.c L2_RET_BSS_SECT);
//  - C++ new (>= 16 B) and malloc (>= 4 KiB) have put BoBo's objects in PSRAM since SF-M6, ISR-touched ones included.
// Residual risk: a driver that DMAs from a peripheral into an rt_malloc buffer WITHOUT invalidating the D-cache (none
// found among the SDMMC / flash paths; audio and LCPU-shared buffers are allocated at start-up, while SRAM is free).
// Failing the allocation instead is what v1934 showed: lost reading progress, Wi-Fi task not created.
#ifndef BOBO_HEAP_SPILL_DEFAULT
#define BOBO_HEAP_SPILL_DEFAULT 1
#endif
static bool g_spill = false;

static void setSpill(bool on) {
  if (struct rt_memheap* h = epd_app_psram_heap()) {
    g_spill = on;
    if (on) {
      rt_memheap_add_to_sys(h);
    } else {
      rt_memheap_remove_from_sys(h);
    }
  }
}

static int bobo_heap_init(void) {
  setSpill(BOBO_HEAP_SPILL_DEFAULT != 0);
  return 0;
}
INIT_APP_EXPORT(bobo_heap_init);  // after epd_memory.c's INIT_PREV bobo_psram_heap_init

// ---- R-23: failed allocations, as memheap.c reports them (rt_memheap_alloc_failed_hook) --------------------------
// Every failed rt_memheap_alloc calls the hook after releasing the heap's lock; SEARCH snapshots carry the largest
// free piece at that moment. SRAM failures are what R-23 is about: count them, keep the last one (size, the largest
// piece then, the thread), print one line at most every 5 s. With spill on, rt_malloc's SRAM failure is followed by
// its try in bobo_ps: a bobo_ps failure of the same size, thread and tick right after is a spill that failed too.
namespace {
struct FailStat {
  uint32_t count = 0;
  uint32_t lastSize = 0;
  uint32_t lastLargest = 0;  // 0 = no snapshot
  uint32_t lastFree = 0;
  uint32_t lastTick = 0;
  uint32_t minLargest = UINT32_MAX;
  char lastThread[RT_NAME_MAX + 1] = {};
};
FailStat g_sramFail, g_psramFail;
uint32_t g_otherFail = 0;       // arenas (Lua, ...) - their own business
uint32_t g_spillTries = 0;      // SRAM failures while spill was on (rt_malloc then tries PSRAM)
uint32_t g_spillFailed = 0;     // ... whose PSRAM try failed as well
rt_thread_t g_lastSramFailThread = nullptr;
uint32_t g_lastSramFailSize = 0;
rt_tick_t g_lastSramFailTick = 0;
rt_tick_t g_lastPrint = 0;
bool g_printed = false;
}  // namespace

#if defined(RT_USING_HOOK) && !defined(RT_USING_MEMHEAP2)
namespace {
void note(FailStat& s, const struct rt_memheap_alloc_failure* f, rt_thread_t self) {
  ++s.count;
  s.lastSize = static_cast<uint32_t>(f->requested);
  s.lastLargest = f->snapshot_valid ? static_cast<uint32_t>(f->largest) : 0;
  s.lastFree = static_cast<uint32_t>(f->snapshot_valid ? f->free_sum : f->available);
  s.lastTick = static_cast<uint32_t>(f->tick);
  if (f->snapshot_valid && s.lastLargest < s.minLargest) s.minLargest = s.lastLargest;
  strncpy(s.lastThread, self ? self->name : "-", RT_NAME_MAX);
  s.lastThread[RT_NAME_MAX] = 0;
}
}  // namespace

extern "C" void rt_memheap_alloc_failed_hook(struct rt_memheap* heap, const struct rt_memheap_alloc_failure* f) {
  if (!heap || !f) return;
  const rt_thread_t self = rt_thread_self();
  const bool sram = strncmp(heap->parent.name, "heap", RT_NAME_MAX) == 0;
  const bool psram = !sram && heap == epd_app_psram_heap();
  bool print = false;
  const rt_base_t level = rt_hw_interrupt_disable();
  if (sram) {
    note(g_sramFail, f, self);
    if (g_spill) ++g_spillTries;
    g_lastSramFailThread = self;
    g_lastSramFailSize = static_cast<uint32_t>(f->requested);
    g_lastSramFailTick = f->tick;
    if (!g_printed || rt_tick_get() - g_lastPrint >= static_cast<rt_tick_t>(rt_tick_from_millisecond(5000))) {
      g_printed = true;
      g_lastPrint = rt_tick_get();
      print = true;
    }
  } else if (psram) {
    note(g_psramFail, f, self);
    if (g_spill && self == g_lastSramFailThread && f->requested == g_lastSramFailSize &&
        f->tick - g_lastSramFailTick <= 1)
      ++g_spillFailed;
  } else {
    ++g_otherFail;
  }
  rt_hw_interrupt_enable(level);
  // Thread context only, interrupts on (the Cortex-M port returns the previous PRIMASK: 0 = they were enabled) and
  // the scheduler unlocked: rt_kprintf takes the console's lock. rt_pm_device_register, for one, reallocs with
  // interrupts off.
  if (print && self && level == 0 && rt_interrupt_get_nest() == 0 && rt_critical_level() == 0) {
    rt_kprintf("BOBO_HEAP sram alloc failed: %u B for %s, largest free %u B of %u B free (#%lu, spill %s)\n",
               static_cast<unsigned>(g_sramFail.lastSize), g_sramFail.lastThread,
               static_cast<unsigned>(g_sramFail.lastLargest), static_cast<unsigned>(g_sramFail.lastFree),
               static_cast<unsigned long>(g_sramFail.count), g_spill ? "on: PSRAM next" : "off");
  }
}
#endif

static void bobo_heap(int argc, char** argv) {
  if (argc > 2 && !strcmp(argv[1], "default")) {
    bobo::mem::sifli_detail::g_defaultSpansPsram = strcmp(argv[2], "sram") != 0;
  } else if (argc > 2 && !strcmp(argv[1], "spill")) {
    setSpill(strcmp(argv[2], "off") != 0);
  } else if (argc > 2 && !strcmp(argv[1], "stacks")) {
    bobo::os::sifli_detail::g_workerStacksPsram = strcmp(argv[2], "sram") != 0;
  }
  rt_kprintf("BOBO_HEAP spill=%s stacks=%s\n", g_spill ? "on" : "off",
             bobo::os::sifli_detail::g_workerStacksPsram ? "psram" : "sram");
  const auto df = bobo::mem::stats(bobo::mem::Default);
  rt_kprintf("BOBO_HEAP default=%s (free=%u largest=%u)\n",
             bobo::mem::sifli_detail::g_defaultSpansPsram ? "both" : "sram", static_cast<unsigned>(df.free),
             static_cast<unsigned>(df.largest));
  const auto in = bobo::mem::stats(bobo::mem::Internal), ps = bobo::mem::stats(bobo::mem::Psram);
  rt_kprintf("BOBO_HEAP new: psram_blocks=%lu sram_blocks=%lu fallbacks=%lu malloc_psram=%lu | sram free=%u min=%u | "
             "psram free=%u min=%u\n",
             static_cast<unsigned long>(g_psramBlocks), static_cast<unsigned long>(g_sramBlocks),
             static_cast<unsigned long>(g_fallbacks), static_cast<unsigned long>(g_mallocPsram),
             static_cast<unsigned>(in.free), static_cast<unsigned>(in.minFree), static_cast<unsigned>(ps.free),
             static_cast<unsigned>(ps.minFree));
  // R-23: the biggest piece one allocation can get now (free list walk, mem_backend.cpp largestFree), and how often
  // SRAM said no - the board log records these before / after a change.
  rt_kprintf("BOBO_HEAP sram largest=%u free=%u min=%u | psram largest=%u free=%u\n", static_cast<unsigned>(in.largest),
             static_cast<unsigned>(in.free), static_cast<unsigned>(in.minFree), static_cast<unsigned>(ps.largest),
             static_cast<unsigned>(ps.free));
  rt_base_t level = rt_hw_interrupt_disable();
  const FailStat sf = g_sramFail, pf = g_psramFail;
  const uint32_t tries = g_spillTries, spillFailed = g_spillFailed, other = g_otherFail;
  rt_hw_interrupt_enable(level);
  rt_kprintf("BOBO_HEAP sram_fail=%lu last=%luB largest_then=%lu free_then=%lu thread=%s ago_ms=%lu min_largest_at_fail=%lu"
             " | spill_tries=%lu spill_failed=%lu spilled~=%lu | psram_fail=%lu last=%luB largest_then=%lu | arena_fail=%lu\n",
             static_cast<unsigned long>(sf.count), static_cast<unsigned long>(sf.lastSize),
             static_cast<unsigned long>(sf.lastLargest), static_cast<unsigned long>(sf.lastFree),
             sf.count ? sf.lastThread : "-",
             sf.count ? static_cast<unsigned long>((rt_tick_get() - sf.lastTick) * 1000u / RT_TICK_PER_SECOND) : 0ul,
             sf.minLargest == UINT32_MAX ? 0ul : static_cast<unsigned long>(sf.minLargest),
             static_cast<unsigned long>(tries), static_cast<unsigned long>(spillFailed),
             static_cast<unsigned long>(tries >= spillFailed ? tries - spillFailed : 0),
             static_cast<unsigned long>(pf.count), static_cast<unsigned long>(pf.lastSize),
             static_cast<unsigned long>(pf.lastLargest), static_cast<unsigned long>(other));
  rt_kprintf("BOBO_HEAP stacks: psram=%lu psram_short=%lu sram=%lu (spawn(): Core::Background workers -> PSRAM)\n",
             static_cast<unsigned long>(bobo::os::sifli_detail::g_stacksPsram),
             static_cast<unsigned long>(bobo::os::sifli_detail::g_stacksPsramShort),
             static_cast<unsigned long>(bobo::os::sifli_detail::g_stacksSram));
}
MSH_CMD_EXPORT(bobo_heap, heap levels and placement: bobo_heap [default both|sram | spill on|off | stacks psram|sram]);
