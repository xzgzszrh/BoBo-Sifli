// bobo-hal SiFli backend: bobo::mem capability bits (no native equivalent on RT-Thread, so own bits
// with the ESP32 meanings). Psram/Exec select bobo-sifli's PSRAM memheap; anything else the SRAM heap.
#pragma once

#define BOBO_MEM_CAP_EXEC (1u << 0)
#define BOBO_MEM_CAP_WORD (1u << 1)
#define BOBO_MEM_CAP_BYTE (1u << 2)
#define BOBO_MEM_CAP_DMA (1u << 3)
#define BOBO_MEM_CAP_PSRAM (1u << 10)
#define BOBO_MEM_CAP_INTERNAL (1u << 11)
#define BOBO_MEM_CAP_DEFAULT (1u << 12)
