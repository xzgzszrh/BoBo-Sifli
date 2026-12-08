// bobo-sifli shim (SF-M6): see FreeRTOS.h
#pragma once
#include "FreeRTOS.h"

#include <bobo/mem.h>

// SF-AUDIO (src/audio/LocalPlayback.cpp: the 40 KiB "local_media" worker): a task whose stack comes from the heap
// `caps` name (bobo::mem caps: PSRAM here); its control block from the system heap. Such a task is never deleted in
// the callers this serves.
inline BaseType_t xTaskCreatePinnedToCoreWithCaps(TaskFunction_t fn, const char* name, uint32_t stackBytes, void* arg,
                                                  UBaseType_t prio, TaskHandle_t* out, BaseType_t, uint32_t caps) {
  void* stack = bobo::mem::alloc(stackBytes, caps);
  auto* tcb = static_cast<rt_thread_t>(rt_malloc(sizeof(struct rt_thread)));
  if (!stack || !tcb ||
      rt_thread_init(tcb, name, fn, arg, stack, stackBytes,
                     bobo::os::sifli_detail::rtPriority(static_cast<uint8_t>(prio)), 10) != RT_EOK) {
    bobo::mem::free(stack);
    rt_free(tcb);
    return pdFAIL;
  }
  if (out) *out = tcb;
  return rt_thread_startup(tcb) == RT_EOK ? pdPASS : pdFAIL;
}
