// bobo-hal SiFli backend for <bobo/os.h>: RT-Thread 3.1 calls. Included at the end of <bobo/os.h>.
// Differences from the ESP32 backend (documented, not hidden):
//  - priorities: TaskSpec::priority keeps the FreeRTOS meaning (bigger = more urgent, 1 = background
//    worker) and is mapped onto RT-Thread's inverted scale (sifli_detail::rtPriority). SF-AUDIO A3 (feature/port
//    83eb9526): kPriorityUi -> RT 10, the level RT-Thread's main thread (BoBo's UI loop) runs at; kPriorityAudioFeed
//    and kPriorityAudioIo above it. One core: a Core::Background task at the UI's priority (BoBo's workers) runs below
//    the UI loop (RT 25), standing in for ESP32's other core;
//  - Core is otherwise ignored (one application core);
//  - RT-Thread 3.1 has no task notifications: notify_* use a per-task semaphore kept in rt_thread::user_data;
//  - binary semaphores are RT-Thread counting semaphores (a give on a given semaphore counts twice);
//  - queue_send with a timeout retries every 2 ms (RT-Thread 3.1 has no blocking send).
#pragma once

#include <rthw.h>

namespace bobo::os {
namespace sifli_detail {
uint64_t nowUs();
uint8_t rtPriority(uint8_t boboPriority, Core core = Core::Any);
bool spawnCaps(const TaskSpec& spec, void (*entry)(void*), void* arg, TaskHandle* handle, uint32_t memCaps);
// R-23 (os_backend.cpp): a background worker's thread with its stack in PSRAM, nullptr when it is not one or PSRAM is
// short (the caller then takes rt_thread_create's SRAM stack).
rt_thread_t createWorkerPsram(const TaskSpec& spec, void (*entry)(void*), void* arg, uint8_t prio);
void noteSramStack(const TaskSpec& spec);
void taskSuspendSelf();
bool taskSuspended(TaskHandle task);
void taskExit();
void taskDelete(TaskHandle task);
uint32_t stackLowWater(TaskHandle task);
void notifyGive(TaskHandle task);
uint32_t notifyTake(bool clearOnExit, Ticks wait);
bool queueSendWait(QueueHandle q, const void* item, Ticks wait);
}  // namespace sifli_detail

BOBO_INLINE uint32_t now_ms() {
  return static_cast<uint32_t>((static_cast<uint64_t>(rt_tick_get()) * 1000u) / RT_TICK_PER_SECOND);
}
BOBO_INLINE uint64_t now_us() { return sifli_detail::nowUs(); }
// feature/port 897f43f7: 32-bit microseconds (wraps after ~71.6 min), = Arduino micros() on ESP32.
BOBO_INLINE uint32_t now_us32() { return static_cast<uint32_t>(sifli_detail::nowUs()); }

BOBO_INLINE void sleep_ms(uint32_t milliseconds) { rt_thread_mdelay(static_cast<rt_int32_t>(milliseconds)); }
BOBO_INLINE void sleep_ticks(Ticks ticks) { rt_thread_delay(ticks); }
BOBO_INLINE void yield() { rt_thread_yield(); }

// v1719 (board 11-23, "[NET] radio task: out of memory" once a second): RT-Thread frees the
// stack and object of an ended thread only in its idle thread. After the Wi-Fi driver's threads ended (radio off) and
// with the CPU busy, they were still held and rt_thread_create failed for NetworkStartup's radio task. A failed create
// now frees the ended threads at once (what the idle thread would do; an ended thread is off the scheduler) and tries
// again - for every task spawned here.
// R-23 (11-25): BoBo's background workers (Core::Background at the UI's priority or below: net, planner, BoBoCloud,
// weather, sync, WeRead jobs ...) get their stack from PSRAM (sifli_detail::createWorkerPsram); rt_thread_create's
// SRAM stack is the fallback. Those 6-12 KiB stacks came and went in the 256 KiB SRAM heap all day and cut it into
// pieces (v1934: the radio task's 6 KiB did not fit any more).
BOBO_INLINE bool spawn(const TaskSpec& spec, void (*entry)(void*), void* arg, TaskHandle* handle) {
  const uint8_t prio = sifli_detail::rtPriority(spec.priority, spec.core);
  rt_thread_t t = sifli_detail::createWorkerPsram(spec, entry, arg, prio);
  if (!t) {
    sifli_detail::noteSramStack(spec);
    t = rt_thread_create(spec.name, entry, arg, spec.stackBytes, prio, 10);
  }
  for (int k = 0; !t && k < 4; ++k) {
    rt_thread_idle_excute();
    t = rt_thread_create(spec.name, entry, arg, spec.stackBytes, prio, 10);
  }
  if (!t || rt_thread_startup(t) != RT_EOK) return false;
  if (handle) *handle = t;
  return true;
}
BOBO_INLINE TaskHandle spawn_static(const TaskSpec& spec, void (*entry)(void*), void* arg, StackWord* stack,
                                    StaticTask* storage) {
  if (rt_thread_init(storage, spec.name, entry, arg, stack, spec.stackBytes,
                     sifli_detail::rtPriority(spec.priority, spec.core), 10) != RT_EOK)
    return nullptr;
  return rt_thread_startup(storage) == RT_EOK ? storage : nullptr;
}
BOBO_INLINE void task_exit() { sifli_detail::taskExit(); }
BOBO_INLINE void task_delete(TaskHandle task) { sifli_detail::taskDelete(task); }
BOBO_INLINE TaskHandle current_task() { return rt_thread_self(); }
// SF-NET: BoBo's UI loop runs on RT-Thread's "main" thread (src/shell.cpp -> bobo_app_tick), the task ESP32 calls
// "loopTask" (Arduino). Shared code that asks "am I the UI task?" by name (NetworkStartup::onUiTask: a user's
// lease, the picker driving the radio itself) gets the ESP32 name for it.
BOBO_INLINE const char* current_task_name() {
  const char* n = rt_thread_self()->name;
  return (n[0] == 'm' && n[1] == 'a' && n[2] == 'i' && n[3] == 'n' && n[4] == 0) ? "loopTask" : n;
}
// SF-NET N1 (feature/port 8394f753): BoBo's UI loop is RT-Thread's main thread.
BOBO_INLINE bool is_ui_task() {
  const char* n = rt_thread_self()->name;
  return n[0] == 'm' && n[1] == 'a' && n[2] == 'i' && n[3] == 'n' && n[4] == 0;
}
BOBO_INLINE uint32_t stack_low_water(TaskHandle task) { return sifli_detail::stackLowWater(task); }

BOBO_INLINE void notify_give(TaskHandle task) { sifli_detail::notifyGive(task); }
BOBO_INLINE void notify_increment(TaskHandle task) { sifli_detail::notifyGive(task); }
BOBO_INLINE uint32_t notify_take(bool clearOnExit, Ticks wait) { return sifli_detail::notifyTake(clearOnExit, wait); }

// A statically created object (*_create_static below) is an RT-Thread system object: detached, not freed.
BOBO_INLINE bool sifli_static(void* h) { return h && rt_object_is_systemobject(static_cast<rt_object_t>(h)); }

BOBO_INLINE MutexHandle mutex_create() { return rt_mutex_create("bobo_mx", RT_IPC_FLAG_PRIO); }
BOBO_INLINE void mutex_destroy(MutexHandle m) {
  if (sifli_static(m))
    rt_mutex_detach(m);
  else
    rt_mutex_delete(m);
}
BOBO_INLINE bool mutex_lock(MutexHandle m, Ticks wait) { return rt_mutex_take(m, wait) == RT_EOK; }
BOBO_INLINE bool mutex_unlock(MutexHandle m) { return rt_mutex_release(m) == RT_EOK; }
BOBO_INLINE TaskHandle mutex_holder(MutexHandle m) { return m->owner; }

BOBO_INLINE RecursiveMutexHandle rmutex_create() { return rt_mutex_create("bobo_rm", RT_IPC_FLAG_PRIO); }
BOBO_INLINE void rmutex_destroy(RecursiveMutexHandle m) { rt_mutex_delete(m); }  // 26-hal 431201b8
BOBO_INLINE bool rmutex_lock(RecursiveMutexHandle m, Ticks wait) { return rt_mutex_take(m, wait) == RT_EOK; }
BOBO_INLINE bool rmutex_unlock(RecursiveMutexHandle m) { return rt_mutex_release(m) == RT_EOK; }
BOBO_INLINE TaskHandle rmutex_holder(RecursiveMutexHandle m) { return m->owner; }

BOBO_INLINE SemaphoreHandle sem_create_binary() { return rt_sem_create("bobo_bs", 0, RT_IPC_FLAG_FIFO); }
BOBO_INLINE SemaphoreHandle sem_create_counting(uint32_t /*max*/, uint32_t initial) {
  return rt_sem_create("bobo_cs", initial, RT_IPC_FLAG_FIFO);
}
BOBO_INLINE void sem_destroy(SemaphoreHandle s) {
  if (sifli_static(s))
    rt_sem_detach(s);
  else
    rt_sem_delete(s);
}
BOBO_INLINE bool sem_take(SemaphoreHandle s, Ticks wait) { return rt_sem_take(s, wait) == RT_EOK; }
BOBO_INLINE bool sem_give(SemaphoreHandle s) { return rt_sem_release(s) == RT_EOK; }
BOBO_INLINE bool sem_give_from_isr(SemaphoreHandle s, IsrYield* woken) {
  if (woken) *woken = 0;
  return rt_sem_release(s) == RT_EOK;
}

BOBO_INLINE QueueHandle queue_create(uint32_t depth, uint32_t itemBytes) {
  return rt_mq_create("bobo_q", itemBytes, depth, RT_IPC_FLAG_FIFO);
}
BOBO_INLINE void queue_destroy(QueueHandle q) {
  if (sifli_static(q))
    rt_mq_detach(q);
  else
    rt_mq_delete(q);
}
BOBO_INLINE bool queue_send(QueueHandle q, const void* item, Ticks wait) {
  return sifli_detail::queueSendWait(q, item, wait);
}
BOBO_INLINE bool queue_send_from_isr(QueueHandle q, const void* item, IsrYield* woken) {
  if (woken) *woken = 0;
  return rt_mq_send(q, const_cast<void*>(item), q->msg_size) == RT_EOK;
}
BOBO_INLINE bool queue_recv(QueueHandle q, void* item, Ticks wait) {
  return rt_mq_recv(q, item, q->msg_size, wait) == RT_EOK;
}
BOBO_INLINE uint32_t queue_waiting(QueueHandle q) { return q->entry; }

// ---- SF-AUDIO A5 (feature/port be047a1d) ---------------------------------------------------------------------
BOBO_INLINE int64_t now_us_i64() { return static_cast<int64_t>(sifli_detail::nowUs()); }
// Stack from bobo::mem `memCaps` memory (PSRAM here), control block from the system heap; both are given back when
// the task has ended (sifli_detail::spawnCaps).
BOBO_INLINE bool spawn_caps(const TaskSpec& spec, void (*entry)(void*), void* arg, TaskHandle* handle,
                            uint32_t memCaps) {
  return sifli_detail::spawnCaps(spec, entry, arg, handle, memCaps);
}
// RT-Thread shows a thread blocked on an IPC object and a suspended one alike (RT_THREAD_SUSPEND): a thread counts as
// suspended only after it parked itself with task_suspend_self() (a small table in os_backend.cpp; rt_thread::user_data
// belongs to the task notifications) - what SF-AUDIO's PsramTask on SiFli did.
BOBO_INLINE bool task_suspended(TaskHandle task) { return sifli_detail::taskSuspended(task); }
BOBO_INLINE void task_suspend_self() { sifli_detail::taskSuspendSelf(); }
BOBO_INLINE MutexHandle mutex_create_static(StaticMutex* storage) {
  return rt_mutex_init(storage, "bobo_smx", RT_IPC_FLAG_PRIO) == RT_EOK ? storage : nullptr;
}
BOBO_INLINE SemaphoreHandle sem_create_binary_static(StaticSemaphore* storage) {
  return rt_sem_init(storage, "bobo_sbs", 0, RT_IPC_FLAG_FIFO) == RT_EOK ? storage : nullptr;
}
BOBO_INLINE QueueHandle queue_create_static(uint32_t depth, uint32_t itemBytes, uint8_t*, StaticQueue* storage) {
  const size_t per = RT_ALIGN(itemBytes, RT_ALIGN_SIZE) + sizeof(void*);  // + struct rt_mq_message (one pointer)
  if (!itemBytes || depth * per > sizeof(storage->pool)) return nullptr;
  return rt_mq_init(&storage->mq, "bobo_sq", storage->pool, itemBytes, sizeof(storage->pool), RT_IPC_FLAG_FIFO) ==
                 RT_EOK
             ? &storage->mq
             : nullptr;
}

}  // namespace bobo::os
