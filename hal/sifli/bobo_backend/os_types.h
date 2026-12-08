// bobo-hal SiFli backend: <bobo/os.h> types are the RT-Thread ones.
#pragma once

#include <rtthread.h>

#include <cstdint>

namespace bobo::os {

// RT-Thread timeouts are signed tick counts; RT_WAITING_FOREVER (-1) waits forever.
using Ticks = rt_int32_t;
using TaskHandle = rt_thread_t;
using StaticTask = struct rt_thread;
using StackWord = uint8_t;  // RT-Thread stacks are sized in bytes
using MutexHandle = rt_mutex_t;
using RecursiveMutexHandle = rt_mutex_t;  // RT-Thread mutexes are recursive for their owner
using SemaphoreHandle = rt_sem_t;
using QueueHandle = rt_mq_t;
using IsrYield = int;  // RT-Thread reschedules on interrupt exit by itself

// One application core (HCPU); the ACPU runs fixed compute components, not tasks. Core::Background still means
// something here: a background task at the UI's priority runs below the UI loop (sifli_detail::rtPriority), as it
// would on ESP32's other core.
enum class Core : int { Any = -1, Background = 0, App = 1 };

// SF-AUDIO A5 (feature/port be047a1d): storage for the *_create_static() calls - an RT-Thread object initialised in
// place. A queue keeps its own small pool: RT-Thread puts a header in front of every message, so the caller's
// FreeRTOS-sized buffer (depth x item bytes) is not big enough and is not used (what the shared code queues this way is
// one pointer deep: LocalPlayback's inbox).
using StaticMutex = struct rt_mutex;
using StaticSemaphore = struct rt_semaphore;
struct StaticQueue {
  struct rt_messagequeue mq;
  uint8_t pool[64];
};

inline constexpr Ticks kForever = RT_WAITING_FOREVER;
inline constexpr Ticks kNoWait = 0;

BOBO_INLINE constexpr Ticks ms(uint32_t milliseconds) {
  return static_cast<Ticks>((static_cast<uint64_t>(milliseconds) * RT_TICK_PER_SECOND + 999u) / 1000u);
}

}  // namespace bobo::os
