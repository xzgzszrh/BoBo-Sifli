// bobo-sifli shim (SF-M6): ESP-IDF heap_caps_* names still used directly by BoBo sources the step-2 codemod
// left (McpTool.h, FontDecompressor ...), forwarded to bobo::mem (same capability meanings, SiFli bits).
#pragma once

#include <bobo/mem.h>

#include <cstddef>
#include <cstdint>

#define MALLOC_CAP_EXEC BOBO_MEM_CAP_EXEC
#define MALLOC_CAP_32BIT BOBO_MEM_CAP_WORD
#define MALLOC_CAP_8BIT BOBO_MEM_CAP_BYTE
#define MALLOC_CAP_DMA BOBO_MEM_CAP_DMA
#define MALLOC_CAP_SPIRAM BOBO_MEM_CAP_PSRAM
#define MALLOC_CAP_INTERNAL BOBO_MEM_CAP_INTERNAL
#define MALLOC_CAP_DEFAULT BOBO_MEM_CAP_DEFAULT

typedef struct {
  size_t total_free_bytes;
  size_t total_allocated_bytes;
  size_t largest_free_block;
  size_t minimum_free_bytes;
  size_t allocated_blocks;
  size_t free_blocks;
  size_t total_blocks;
} multi_heap_info_t;

inline void* heap_caps_malloc(size_t n, uint32_t caps) { return bobo::mem::alloc(n, caps); }
inline void* heap_caps_calloc(size_t c, size_t n, uint32_t caps) { return bobo::mem::calloc(c, n, caps); }
inline void* heap_caps_realloc(void* p, size_t n, uint32_t caps) { return bobo::mem::realloc(p, n, caps); }
inline void* heap_caps_aligned_alloc(size_t a, size_t n, uint32_t caps) { return bobo::mem::alloc_aligned(a, n, caps); }
inline void* heap_caps_malloc_prefer(size_t n, size_t, uint32_t a, uint32_t b) {
  return bobo::mem::alloc_prefer(n, a, b);
}
inline void heap_caps_free(void* p) { bobo::mem::free(p); }
inline size_t heap_caps_get_free_size(uint32_t caps) { return bobo::mem::free_size(caps); }
inline size_t heap_caps_get_largest_free_block(uint32_t caps) { return bobo::mem::largest_free_block(caps); }
inline size_t heap_caps_get_minimum_free_size(uint32_t caps) { return bobo::mem::min_free_size(caps); }
inline size_t heap_caps_get_total_size(uint32_t caps) { return bobo::mem::total_size(caps); }
inline void heap_caps_get_info(multi_heap_info_t* info, uint32_t caps) {
  if (!info) return;
  const auto s = bobo::mem::stats(caps);
  *info = multi_heap_info_t{s.free, s.total - s.free, bobo::mem::largest_free_block(caps), s.minFree, 0, 0, 0};
}
inline bool heap_caps_check_integrity_all(bool) { return true; }
inline size_t esp_get_free_heap_size() { return bobo::mem::free_size(MALLOC_CAP_INTERNAL); }
inline size_t esp_get_minimum_free_heap_size() { return bobo::mem::min_free_size(MALLOC_CAP_INTERNAL); }
inline bool esp_ptr_external_ram(const void* p) {
  // PSRAM on the SF32LB57 HCPU: 0x60000000.. (MPI1, 8 MiB OPI PSRAM aliasing).
  const uintptr_t a = reinterpret_cast<uintptr_t>(p);
  return a >= 0x60000000u && a < 0x70000000u;
}
inline bool esp_ptr_internal(const void* p) { return !esp_ptr_external_ram(p); }
