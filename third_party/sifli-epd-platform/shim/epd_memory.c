/* SPDX-License-Identifier: Apache-2.0
 * Subset of SiFli-EPD-Platform src/platform/epd_memory.c for bobo-sifli.
 * The platform shares the LVGL app_mem heap (app_image_psram_memheap); bobo-sifli
 * does not link LVGL, so it owns a dedicated retained PSRAM heap instead. The
 * same heap backs bobo::mem::alloc(Psram) (hal/sifli/mem.cpp).
 */
#include "epd_memory.h"
#include <rthw.h>
#include "mem_section.h"

#ifndef BOBO_PSRAM_HEAP_SIZE
#define BOBO_PSRAM_HEAP_SIZE (6u * 1024u * 1024u)
#endif

L2_RET_BSS_SECT_BEGIN(bobo_psram_heap)
ALIGN(64) static uint8_t bobo_psram_pool[BOBO_PSRAM_HEAP_SIZE] L2_RET_BSS_SECT(bobo_psram_heap);
L2_RET_BSS_SECT_END

static struct rt_memheap bobo_psram_memheap;
static rt_bool_t bobo_psram_ready;

static int bobo_psram_heap_init(void)
{
    if (rt_memheap_init(&bobo_psram_memheap, "bobo_ps", bobo_psram_pool, sizeof(bobo_psram_pool)) == RT_EOK)
        bobo_psram_ready = RT_TRUE;
    return 0;
}
INIT_PREV_EXPORT(bobo_psram_heap_init);

struct rt_memheap *epd_app_psram_heap(void)
{
    return bobo_psram_ready ? &bobo_psram_memheap : RT_NULL;
}

void *epd_app_alloc(size_t size, epd_app_memory_t region)
{
    if (!size) return RT_NULL;
    if (region == EPD_APP_PSRAM)
        return bobo_psram_ready ? rt_memheap_alloc(&bobo_psram_memheap, size) : RT_NULL;
    return rt_malloc(size);
}

void epd_app_free(void *memory)
{
    /* RT_USING_MEMHEAP_AS_HEAP: each allocation records its owning heap. */
    rt_free(memory);
}

size_t epd_app_psram_available(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    size_t available = bobo_psram_ready ? bobo_psram_memheap.available_size : 0;
    rt_hw_interrupt_enable(level);
    return available;
}

#ifdef RT_USING_PM
/* The platform's power coordinator is not part of bobo-sifli. */
void epd_power_notify(void) {}
#endif
