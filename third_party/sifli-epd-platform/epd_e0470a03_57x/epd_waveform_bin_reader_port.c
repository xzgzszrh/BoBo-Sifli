/*
 * SPDX-FileCopyrightText: 2026 SiFli Technologies(Nanjing) Co., Ltd
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <rtthread.h>
#include "mem_map.h"
#include "drv_flash.h"
#include "epd_memory.h"

#ifdef EPD_WAVEFORM_USE_BIN

#include <stdint.h>
#include <stddef.h>

/*
 * These three functions are called by libepd_waveform_bin_reader_gcc.a.
 * They are declared as extern in epd_waveform_bin_reader.h:
 *   extern void *waveform_bin_reader_malloc(size_t size);
 *   extern void waveform_bin_reader_free(void *ptr);
 *   extern int waveform_bin_reader_read_data(uint32_t offset, uint8_t *buf, uint32_t size);
 */

void *waveform_bin_reader_malloc(size_t size)
{
    return epd_app_alloc(size, EPD_APP_PSRAM);
}

void waveform_bin_reader_free(void *ptr)
{
    epd_app_free(ptr);
}

#ifdef BOBO_AB_LAYOUT
/* BoBo A/B layout (SF-M3): the waveform is linked into each slot image
 * (src/embedded_assets.c) instead of a fixed wave_table partition. */
#include <string.h>
extern const uint8_t bobo_waveform_bin[], bobo_waveform_bin_end[];
int waveform_bin_reader_read_data(uint32_t offset, uint8_t *buf, uint32_t size)
{
    /* Same bound as the old partition; bytes past the file read as 0xFF like its erased tail. */
    const uint32_t file = (uint32_t)(bobo_waveform_bin_end - bobo_waveform_bin);
    if (offset > CUSTOM_EPD_WAVE_TABLE_SIZE || size > CUSTOM_EPD_WAVE_TABLE_SIZE - offset)
        return -RT_ERROR;
    uint32_t n = offset < file ? file - offset : 0;
    if (n > size)
        n = size;
    memcpy(buf, bobo_waveform_bin + offset, n);
    memset(buf + n, 0xFF, size - n);
    return (int)size;
}
#else
int waveform_bin_reader_read_data(uint32_t offset, uint8_t *buf, uint32_t size)
{
    if (offset > CUSTOM_EPD_WAVE_TABLE_SIZE ||
        size > CUSTOM_EPD_WAVE_TABLE_SIZE - offset)
        return -RT_ERROR;
    return rt_flash_read(CUSTOM_EPD_WAVE_TABLE_START_ADDR + offset, buf, (int)size);
}
#endif /* BOBO_AB_LAYOUT */

#endif /* EPD_WAVEFORM_USE_BIN */
