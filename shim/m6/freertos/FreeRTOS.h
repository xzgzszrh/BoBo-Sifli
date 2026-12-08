// bobo-sifli shim (SF-M6): the FreeRTOS calls BoBo sources still make directly (Planner.cpp, AppStoreSession.h,
// ... - the step-2 codemod left them), as inline forwarders to bobo::os (RT-Thread). Ticks = RT-Thread ticks
// (1 kHz on this board, so pdMS_TO_TICKS is the identity as on ESP32). freertos/{task,semphr,queue}.h include
// this file. Not a FreeRTOS port: only the names those sources use.
#pragma once

#include <rthw.h>
#include <rtthread.h>

#include <bobo/os.h>

#include <cstdint>

typedef int32_t BaseType_t;
typedef uint32_t UBaseType_t;
typedef rt_int32_t TickType_t;
typedef rt_thread_t TaskHandle_t;
// SF-AUDIO: src/ai/VoiceAudio.h holds its task handles as FreeRTOS's control block type (struct tskTaskControlBlock *,
// what TaskHandle_t is on ESP32); here a TaskHandle_t is an rt_thread_t.
#define tskTaskControlBlock rt_thread
typedef rt_mutex_t SemaphoreHandle_t;  // mutex or semaphore: see xSemaphoreCreate* below
typedef rt_mq_t QueueHandle_t;
typedef struct rt_thread StaticTask_t;
typedef uint8_t StackType_t;
typedef void (*TaskFunction_t)(void*);
typedef struct {
  int unused;
} portMUX_TYPE;

#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define pdFAIL 0
#define portMAX_DELAY RT_WAITING_FOREVER
#define portTICK_PERIOD_MS (1000 / RT_TICK_PER_SECOND)
#define configTICK_RATE_HZ RT_TICK_PER_SECOND
#define tskNO_AFFINITY (-1)
#define portMUX_INITIALIZER_UNLOCKED {0}
#define pdMS_TO_TICKS(ms) (static_cast<TickType_t>(bobo::os::ms(static_cast<uint32_t>(ms))))
#define configMAX_PRIORITIES 25
#define portNUM_PROCESSORS 1

namespace bobo_sifli_freertos {
inline rt_base_t& criticalLevel() {
  static rt_base_t level;
  return level;
}
// SemaphoreHandle_t is one type in FreeRTOS for mutexes and semaphores; RT-Thread has two objects. A handle
// made by xSemaphoreCreateBinary/Counting is an rt_sem_t stored in the same pointer type.
inline bool isSem(void* h) { return h && rt_object_get_type(static_cast<rt_object_t>(h)) == RT_Object_Class_Semaphore; }
}  // namespace bobo_sifli_freertos

#define portENTER_CRITICAL(mux) (bobo_sifli_freertos::criticalLevel() = rt_hw_interrupt_disable())
#define portEXIT_CRITICAL(mux) rt_hw_interrupt_enable(bobo_sifli_freertos::criticalLevel())
#define taskENTER_CRITICAL(mux) portENTER_CRITICAL(mux)
#define taskEXIT_CRITICAL(mux) portEXIT_CRITICAL(mux)

// ---- tasks ------------------------------------------------------------------------------------------------
inline BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char* name, uint32_t stackBytes, void* arg,
                                          UBaseType_t prio, TaskHandle_t* out, BaseType_t core) {
  const bobo::os::TaskSpec spec{name, stackBytes, static_cast<uint8_t>(prio),
                                core < 0 ? bobo::os::Core::Any : static_cast<bobo::os::Core>(core)};
  return bobo::os::spawn(spec, fn, arg, out) ? pdPASS : pdFAIL;
}
inline BaseType_t xTaskCreate(TaskFunction_t fn, const char* name, uint32_t stackBytes, void* arg, UBaseType_t prio,
                              TaskHandle_t* out) {
  return xTaskCreatePinnedToCore(fn, name, stackBytes, arg, prio, out, tskNO_AFFINITY);
}
inline TaskHandle_t xTaskCreateStaticPinnedToCore(TaskFunction_t fn, const char* name, uint32_t stackBytes, void* arg,
                                                  UBaseType_t prio, StackType_t* stack, StaticTask_t* tcb,
                                                  BaseType_t core) {
  const bobo::os::TaskSpec spec{name, stackBytes, static_cast<uint8_t>(prio),
                                core < 0 ? bobo::os::Core::Any : static_cast<bobo::os::Core>(core)};
  return bobo::os::spawn_static(spec, fn, arg, stack, tcb);
}
inline void vTaskDelete(TaskHandle_t t) {
  if (t)
    bobo::os::task_delete(t);
  else
    bobo::os::task_exit();
}
inline void vTaskDelay(TickType_t t) { rt_thread_delay(t > 0 ? t : 0); }
inline void vTaskSuspend(TaskHandle_t t) { rt_thread_suspend(t ? t : rt_thread_self()); }
inline void vTaskResume(TaskHandle_t t) { rt_thread_resume(t); }
inline TickType_t xTaskGetTickCount() { return static_cast<TickType_t>(rt_tick_get()); }
inline TaskHandle_t xTaskGetCurrentTaskHandle() { return rt_thread_self(); }
inline UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t t) { return bobo::os::stack_low_water(t); }
inline const char* pcTaskGetName(TaskHandle_t t) { return t ? t->name : rt_thread_self()->name; }
inline void xTaskNotifyGive(TaskHandle_t t) { bobo::os::notify_give(t); }
inline uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t wait) { return bobo::os::notify_take(clear != 0, wait); }
inline BaseType_t xPortGetCoreID() { return 1; }
inline void taskYIELD() { rt_thread_yield(); }
inline UBaseType_t uxTaskGetNumberOfTasks() { return 0; }  // diagnostics only
typedef enum { eRunning = 0, eReady, eBlocked, eSuspended, eDeleted, eInvalid } eTaskState;
inline eTaskState eTaskGetState(TaskHandle_t t) {
  if (!t) return eInvalid;
  const rt_uint8_t s = t->stat & RT_THREAD_STAT_MASK;
  return s == RT_THREAD_CLOSE ? eDeleted : s == RT_THREAD_SUSPEND ? eBlocked : s == RT_THREAD_RUNNING ? eRunning : eReady;
}

// ---- semaphores / mutexes -----------------------------------------------------------------------------------
inline SemaphoreHandle_t xSemaphoreCreateMutex() { return bobo::os::mutex_create(); }
inline SemaphoreHandle_t xSemaphoreCreateRecursiveMutex() { return bobo::os::rmutex_create(); }
inline SemaphoreHandle_t xSemaphoreCreateBinary() {
  return reinterpret_cast<SemaphoreHandle_t>(bobo::os::sem_create_binary());
}
inline SemaphoreHandle_t xSemaphoreCreateCounting(UBaseType_t max, UBaseType_t initial) {
  return reinterpret_cast<SemaphoreHandle_t>(bobo::os::sem_create_counting(max, initial));
}
inline BaseType_t xSemaphoreTake(SemaphoreHandle_t h, TickType_t wait) {
  if (bobo_sifli_freertos::isSem(h)) return bobo::os::sem_take(reinterpret_cast<rt_sem_t>(h), wait) ? pdTRUE : pdFALSE;
  return bobo::os::mutex_lock(h, wait) ? pdTRUE : pdFALSE;
}
inline BaseType_t xSemaphoreGive(SemaphoreHandle_t h) {
  if (bobo_sifli_freertos::isSem(h)) return bobo::os::sem_give(reinterpret_cast<rt_sem_t>(h)) ? pdTRUE : pdFALSE;
  return bobo::os::mutex_unlock(h) ? pdTRUE : pdFALSE;
}
inline BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t h, TickType_t wait) { return xSemaphoreTake(h, wait); }
inline BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t h) { return xSemaphoreGive(h); }
inline BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t h, BaseType_t*) { return xSemaphoreGive(h); }
inline void vSemaphoreDelete(SemaphoreHandle_t h) {
  // SF-AUDIO: statically created ones (xSemaphoreCreate*Static below) are detached, not freed.
  if (h && rt_object_is_systemobject(reinterpret_cast<rt_object_t>(h))) {
    if (bobo_sifli_freertos::isSem(h))
      rt_sem_detach(reinterpret_cast<rt_sem_t>(h));
    else
      rt_mutex_detach(h);
    return;
  }
  if (bobo_sifli_freertos::isSem(h))
    bobo::os::sem_destroy(reinterpret_cast<rt_sem_t>(h));
  else if (h)
    bobo::os::mutex_destroy(h);
}

// SF-AUDIO (src/audio/LocalPlayback.cpp): static creation into caller storage - an RT-Thread mutex / semaphore
// object initialised in place (take/give/delete above tell them apart by object class, as for the dynamic ones).
typedef union {
  struct rt_mutex mutex;
  struct rt_semaphore sem;
} StaticSemaphore_t;
inline SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t* b) {
  return rt_mutex_init(&b->mutex, "fmtx", RT_IPC_FLAG_PRIO) == RT_EOK ? &b->mutex : nullptr;
}
inline SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t* b) {
  return rt_sem_init(&b->sem, "fbin", 0, RT_IPC_FLAG_PRIO) == RT_EOK ? reinterpret_cast<SemaphoreHandle_t>(&b->sem)
                                                                    : nullptr;
}

// ---- queues ---------------------------------------------------------------------------------------------------
inline QueueHandle_t xQueueCreate(UBaseType_t depth, UBaseType_t item) { return bobo::os::queue_create(depth, item); }
// SF-AUDIO (src/audio/LocalPlayback.cpp: a one-slot mailbox of a pointer): an RT-Thread message queue initialised in
// the caller's StaticQueue_t with its own small pool - RT-Thread keeps a header per message, so the FreeRTOS storage
// (depth x item bytes) is not big enough and is left unused. Null when depth x item does not fit the pool.
typedef struct {
  struct rt_messagequeue mq;
  uint8_t pool[64];
} StaticQueue_t;
inline QueueHandle_t xQueueCreateStatic(UBaseType_t depth, UBaseType_t item, uint8_t*, StaticQueue_t* q) {
  const size_t per = RT_ALIGN(item, RT_ALIGN_SIZE) + sizeof(void*);  // + struct rt_mq_message (one pointer)
  if (!item || depth * per > sizeof(q->pool)) return nullptr;
  return rt_mq_init(&q->mq, "fq", q->pool, item, sizeof(q->pool), RT_IPC_FLAG_FIFO) == RT_EOK ? &q->mq : nullptr;
}
inline BaseType_t xQueueSend(QueueHandle_t q, const void* item, TickType_t wait) {
  return bobo::os::queue_send(q, item, wait) ? pdTRUE : pdFALSE;
}
#define xQueueSendToBack xQueueSend
inline BaseType_t xQueueReceive(QueueHandle_t q, void* item, TickType_t wait) {
  return bobo::os::queue_recv(q, item, wait) ? pdTRUE : pdFALSE;
}
// FreeRTOS mutexes are queues: peeking one tells whether it is free (RenderLock::peek).
inline BaseType_t xQueuePeek(rt_mutex_t m, void*, TickType_t) { return m && m->owner == RT_NULL ? pdTRUE : pdFALSE; }
inline BaseType_t xQueuePeek(QueueHandle_t q, void* item, TickType_t wait) {
  if (!bobo::os::queue_recv(q, item, wait)) return pdFALSE;
  rt_mq_urgent(q, item, q->msg_size);  // back to the front
  return pdTRUE;
}
inline UBaseType_t uxQueueMessagesWaiting(QueueHandle_t q) { return bobo::os::queue_waiting(q); }
inline void vQueueDelete(QueueHandle_t q) { bobo::os::queue_destroy(q); }
inline BaseType_t xQueueReset(QueueHandle_t q) {
  rt_mq_control(q, RT_IPC_CMD_RESET, nullptr);
  return pdPASS;
}
