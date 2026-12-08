/* SF-INT: lib/opus on SiFli (built with CUSTOM_SUPPORT, app/SConscript). The non-thread-safe pseudo-stack
 * (NONTHREADSAFE_PSEUDOSTACK, GLOBAL_STACK_SIZE = 120,000 B, allocated on first use and then kept) goes to PSRAM:
 * plain malloc() is the SoC heap here, which has about 110 KiB free at Home and would not hold it. On ESP32,
 * malloc() already puts a block this size in PSRAM. Everything else keeps opus_alloc() = malloc(). */
#ifndef BOBO_SIFLI_OPUS_CUSTOM_SUPPORT_H
#define BOBO_SIFLI_OPUS_CUSTOM_SUPPORT_H

#include <stddef.h>

void *bobo_sifli_opus_scratch(size_t size); /* app/opus_sifli.cpp */

#define OVERRIDE_OPUS_ALLOC_SCRATCH
static inline void *opus_alloc_scratch(size_t size) { return bobo_sifli_opus_scratch(size); }

#endif
