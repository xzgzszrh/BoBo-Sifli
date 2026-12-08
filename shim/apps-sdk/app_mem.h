/* bobo-sifli STEP9: the RT_MODULE_MEM_CUSTOM hook of RT-Thread's dlmodule (SiFli-SDK libdl/dlmodule.h:
 *   #if defined(SOLUTION) || defined(RT_MODULE_MEM_CUSTOM)
 *     #include "app_mem.h"
 *     #define dlm_malloc(x) app_cache_alloc(x, CACHE_PSRAM)
 *     #define dlm_free      app_cache_free
 * ). The platform's app_mem.h is LVGL's image cache (middleware/lvgl), which bobo-sifli does not build; here the
 * two functions put module code/data, symbol tables and file buffers on bobo-sifli's PSRAM heap (epd_memory.c,
 * the heap behind bobo::mem Psram) - executable PSRAM, which is what the platform's app_cache_alloc(CACHE_PSRAM)
 * gives its .sap apps too. Defined in app/apps/appabi_sifli.cpp. Only dlmodule.h includes this header (global
 * include path, shim/apps-sdk holds nothing else). */
#ifndef BOBO_SIFLI_APP_MEM_H
#define BOBO_SIFLI_APP_MEM_H

#include <rtthread.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef CACHE_PSRAM
#define CACHE_PSRAM 2
#endif

void *app_cache_alloc(size_t size, int type);
void app_cache_free(void *p);

#ifdef __cplusplus
}
#endif

#endif
