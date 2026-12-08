// bobo-hal SiFli backend for <bobo/mem.h>. Included at the end of <bobo/mem.h>.
// SRAM = the RT-Thread system heap (rt_malloc, RT_USING_MEMHEAP_AS_HEAP); PSRAM = bobo-sifli's own retained
// PSRAM memheap (third_party/sifli-epd-platform/shim/epd_memory.c). The heap functions are out of line
// (hal/sifli/mem_backend.cpp): unlike heap_caps_* they are not a single native call.
#pragma once

namespace bobo::mem {
namespace sifli_detail {
void* alloc(size_t bytes, uint32_t caps);
void* realloc(void* ptr, size_t bytes, uint32_t caps);
void* allocAligned(size_t alignment, size_t bytes, uint32_t caps);
void free(void* ptr);
HeapStats stats(uint32_t caps);
}  // namespace sifli_detail

BOBO_INLINE void* alloc(size_t bytes, uint32_t caps) { return sifli_detail::alloc(bytes, caps); }
BOBO_INLINE void* calloc(size_t count, size_t size, uint32_t caps) {
  if (size && count > static_cast<size_t>(-1) / size) return nullptr;
  void* p = sifli_detail::alloc(count * size, caps);
  if (p) __builtin_memset(p, 0, count * size);
  return p;
}
BOBO_INLINE void* realloc(void* ptr, size_t bytes, uint32_t caps) { return sifli_detail::realloc(ptr, bytes, caps); }
BOBO_INLINE void* alloc_aligned(size_t alignment, size_t bytes, uint32_t caps) {
  return sifli_detail::allocAligned(alignment, bytes, caps);
}
BOBO_INLINE void* alloc_prefer(size_t bytes, uint32_t first, uint32_t second) {
  void* p = sifli_detail::alloc(bytes, first);
  return p ? p : sifli_detail::alloc(bytes, second);
}
BOBO_INLINE void* calloc_prefer(size_t count, size_t size, uint32_t first, uint32_t second) {
  void* p = calloc(count, size, first);
  return p ? p : calloc(count, size, second);
}
BOBO_INLINE void* realloc_prefer(void* ptr, size_t bytes, uint32_t first, uint32_t second) {
  void* p = sifli_detail::realloc(ptr, bytes, first);
  return p ? p : sifli_detail::realloc(ptr, bytes, second);
}
BOBO_INLINE void free(void* ptr) { sifli_detail::free(ptr); }

BOBO_INLINE HeapStats stats(uint32_t caps) { return sifli_detail::stats(caps); }
BOBO_INLINE size_t free_size(uint32_t caps) { return sifli_detail::stats(caps).free; }
BOBO_INLINE size_t largest_free_block(uint32_t caps) { return sifli_detail::stats(caps).largest; }
BOBO_INLINE size_t min_free_size(uint32_t caps) { return sifli_detail::stats(caps).minFree; }
BOBO_INLINE size_t total_size(uint32_t caps) { return sifli_detail::stats(caps).total; }

}  // namespace bobo::mem
