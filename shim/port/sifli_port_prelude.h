// bobo-sifli shim (SF-M5): force-included (-include) into the BoBo files of the GfxRenderer group only
// (ui/SConscript BoBoGfx). They compile unchanged on ESP32 because Arduino/ESP-IDF headers arrive
// transitively (Logging.h -> Arduino.h); on SiFli these are the pieces they use without including:
//   millis()/micros()        GfxRenderer.cpp, SdCardFontAdvance/Prewarm.cpp      -> bobo::os time
//   ESP.getFreeHeap()/getMaxAllocHeap()/restart()  SdCardFont*.cpp, GfxRenderer.cpp -> bobo::mem internal heap
//   memcpy without <cstring>  FontDecompressor.cpp
//   std::mutex                BidiUtils.cpp (newlib here has no gthreads)          -> rt_mutex
// Each line is a SiFli -> HAL request: with them done in the
// shared code (bobo::os::now_ms, bobo::mem stats, bobo::os mutex, <cstring>) this file goes away.
#pragma once

#ifdef __cplusplus
#include <rtthread.h>

#include <bobo/mem.h>
#include <bobo/os.h>

#include <sys/time.h>

#include <cstdint>
#include <cstring>
#include <ctime>

// SF-INT: shared headers hold FreeRTOS handles by their ESP-IDF struct names (src/ai/VoiceAssistant.h and
// src/mcp/McpService.h: `QueueDefinition*` = SemaphoreHandle_t = bobo::os::MutexHandle on ESP32; VoiceAudio.h,
// VoiceAssistant.h, McpService.h: `tskTaskControlBlock*` = TaskHandle_t). On SiFli those handles are rt_mutex_t /
// rt_thread_t (shim/m6/freertos/FreeRTOS.h, hal/sifli/bobo_backend/os_types.h): the names map to the RT-Thread
// objects here, before any header, so every translation unit sees one type (a HAL request: handle types
// in bobo::os).
#define QueueDefinition rt_mutex
#define tskTaskControlBlock rt_thread

// newlib's sys/time.h here (RT-Thread libc) has no settimeofday; SiFli's sets the RTC (app/hal_sifli.cpp).
extern "C" int settimeofday(const struct timeval* tv, const struct timezone* tz);

inline uint32_t millis() { return bobo::os::now_ms(); }
inline uint32_t micros() { return static_cast<uint32_t>(bobo::os::now_us()); }
inline void delay(uint32_t ms) { bobo::os::sleep_ms(ms); }

struct SifliEspShim {
  // ESP32 Arduino: internal heap (malloc/new land there on SiFli too: 256 KiB SRAM).
  uint32_t getFreeHeap() const { return static_cast<uint32_t>(bobo::mem::stats(bobo::mem::Internal).free); }
  uint32_t getMaxAllocHeap() const {
    return static_cast<uint32_t>(bobo::mem::largest_free_block(bobo::mem::Internal));
  }
  uint32_t getFreePsram() const { return static_cast<uint32_t>(bobo::mem::stats(bobo::mem::Psram).free); }
  uint32_t getPsramSize() const { return static_cast<uint32_t>(bobo::mem::stats(bobo::mem::Psram).total); }
  uint32_t getMaxAllocPsram() const {
    return static_cast<uint32_t>(bobo::mem::largest_free_block(bobo::mem::Psram));
  }
  uint32_t getMinFreePsram() const { return static_cast<uint32_t>(bobo::mem::stats(bobo::mem::Psram).minFree); }
  uint32_t getHeapSize() const { return static_cast<uint32_t>(bobo::mem::stats(bobo::mem::Internal).total); }
  uint32_t getMinFreeHeap() const { return static_cast<uint32_t>(bobo::mem::stats(bobo::mem::Internal).minFree); }
  uint32_t getCpuFreqMHz() const { return 240; }
  const char* getSdkVersion() const { return "SiFli-SDK"; }
  [[noreturn]] void restart() const {
    rt_hw_cpu_reset();
    for (;;) {
    }
  }
};
inline SifliEspShim ESP;

namespace std {
// Enough of std::mutex for std::lock_guard / std::unique_lock: an RT-Thread mutex, created on first use
// (static objects are constructed before the scheduler runs).
class mutex {
 public:
  constexpr mutex() noexcept = default;
  mutex(const mutex&) = delete;
  mutex& operator=(const mutex&) = delete;
  void lock() { rt_mutex_take(get(), RT_WAITING_FOREVER); }
  bool try_lock() { return rt_mutex_take(get(), 0) == RT_EOK; }
  void unlock() { rt_mutex_release(get()); }

 private:
  rt_mutex_t get() {
    if (!m_) {
      rt_mutex_t m = rt_mutex_create("std_mtx", RT_IPC_FLAG_PRIO);
      rt_enter_critical();
      if (!m_) {
        m_ = m;
        m = nullptr;
      }
      rt_exit_critical();
      if (m) rt_mutex_delete(m);
    }
    return m_;
  }
  rt_mutex_t m_ = nullptr;
};
// RT-Thread mutexes are recursive for their owner already.
class recursive_mutex : public mutex {};
}  // namespace std
#endif
