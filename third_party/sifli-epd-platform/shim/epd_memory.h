/* SPDX-License-Identifier: Apache-2.0
 * Subset of SiFli-EPD-Platform src/platform/epd_memory.h (same API) for bobo-sifli.
 */
#ifndef EPD_MEMORY_H
#define EPD_MEMORY_H

#include <rtthread.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { EPD_APP_SRAM, EPD_APP_PSRAM } epd_app_memory_t;

/* PSRAM allocations come from bobo-sifli's own retained PSRAM memheap
 * (shim/epd_memory.c, BOBO_PSRAM_HEAP_SIZE) and never spill into SRAM. */
void *epd_app_alloc(size_t size, epd_app_memory_t region);
void epd_app_free(void *memory);
size_t epd_app_psram_available(void);
/* bobo-sifli: the heap itself, for bobo::mem statistics (NULL before init). */
struct rt_memheap *epd_app_psram_heap(void);

#ifdef __cplusplus
}
#endif

#endif
