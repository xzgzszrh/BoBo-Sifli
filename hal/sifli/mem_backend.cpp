// bobo-hal SiFli backend: <bobo/mem.h> heaps and the bobo::mem::Arena proposal (<bobo/arena.h>).
#include <bobo/arena.h>
#include <bobo/mem.h>
#include <rthw.h>
#include <rtthread.h>

#include <cstring>

extern "C" {
#include "epd_memory.h"
}

namespace bobo::mem {
namespace sifli_detail {
namespace {

bool wantsPsram(uint32_t caps) { return (caps & (Psram | Exec)) != 0; }

// alloc_aligned keeps [original pointer][kAlignedMagic] in the 8 bytes before the aligned block, so that
// free() can tell it apart from a plain memheap block (whose preceding word is a heap-item pointer field).
constexpr uint32_t kAlignedMagic = 0xB0B0A119u;

struct rt_memheap* systemHeap();

void* rawAlloc(size_t bytes, uint32_t caps) {
  if (!bytes) return nullptr;
  if (wantsPsram(caps)) {
    struct rt_memheap* h = epd_app_psram_heap();
    return h ? rt_memheap_alloc(h, bytes) : nullptr;
  }
  // An explicit Internal / DMA request stays in SRAM even when the PSRAM heap is linked to rt_malloc (bobo_heap
  // spill on: rt_malloc then takes PSRAM once SRAM has no piece left).
  if ((caps & (Internal | Dma)) != 0) {
    if (struct rt_memheap* h = systemHeap()) return rt_memheap_alloc(h, bytes);
  }
  return rt_malloc(bytes);
}

// The biggest block one allocation can get from a memheap: its free list walked under the heap's own lock, the way
// memheap.c's failure snapshot does (MEMITEM_SIZE = usable bytes, what rt_memheap_alloc compares against). memheap
// keeps no such figure; v31-v807 reported the free total instead, so BoBo's MemoryReclaim::ensurePsram() (shared
// code, which trusts heap_caps_get_largest_free_block) believed the Lua arena (1.19 MB) fitted a fragmented PSRAM heap
// and freed none of the reader's caches: after a book, a lock and a network session, lua-2048 failed with "no memory
// (arena 0x0)" while 2.35 MB were free in pieces (v807, log 46). Outside a thread / inside an interrupt or a critical
// section the heap cannot be locked: the free total is returned as before.
size_t largestFree(struct rt_memheap* h, size_t fallback) {
  if (!h || !rt_thread_self() || rt_interrupt_get_nest() != 0 || rt_critical_level() != 0) return fallback;
  if (rt_sem_take(&h->lock, RT_WAITING_FOREVER) != RT_EOK) return fallback;
  constexpr uintptr_t kItem = RT_ALIGN(sizeof(struct rt_memheap_item), RT_ALIGN_SIZE);  // memheap.c RT_MEMHEAP_SIZE
  size_t largest = 0;
  for (struct rt_memheap_item* it = h->free_list->next_free; it != h->free_list; it = it->next_free) {
    const size_t n = reinterpret_cast<uintptr_t>(it->next) - reinterpret_cast<uintptr_t>(it) - kItem;
    if (n > largest) largest = n;
  }
  rt_sem_release(&h->lock);
  return largest;
}

// The SRAM system heap (RT_USING_MEMHEAP_AS_HEAP: memheap.c's static _heap, a kernel object named "heap").
struct rt_memheap* systemHeap() {
  static struct rt_memheap* h = nullptr;
  if (!h) h = reinterpret_cast<struct rt_memheap*>(rt_object_find("heap", RT_Object_Class_MemHeap));
  return h;
}

// Default-capability queries alone (MALLOC_CAP_DEFAULT, MemoryManager's MemPool::Default): where a plain new /
// malloc can land. On the ESP32 PSRAM boards that is internal RAM and PSRAM (malloc spills there), and on SiFli C++
// new >= 16 B and malloc >= 4 KiB go to PSRAM first (app/heap_sifli.cpp).
bool defaultOnly(uint32_t caps) {
  return (caps & BOBO_MEM_CAP_DEFAULT) != 0 && (caps & (Psram | Exec | Internal | Dma)) == 0;
}

}  // namespace

// true: a Default query counts both heaps, as on the ESP32 PSRAM boards (free = SRAM + PSRAM, largest = the larger
// of the two). Before v1935 it counted SRAM only: MemoryManager::ensureFree() - called by layout (WordStore,
// TextBlock, the chapter parser) and by a TTF glyph fault when an allocation failed - saw ~7 KB free while reading
// and evicted every glyph cache although the allocation it was making room for lands in PSRAM (1.6 MB free).
// bobo_heap default both|sram switches it at run time (A/B on the board).
bool g_defaultSpansPsram = true;

void* alloc(size_t bytes, uint32_t caps) { return rawAlloc(bytes, caps); }

void* realloc(void* ptr, size_t bytes, uint32_t caps) {
  if (!ptr) return rawAlloc(bytes, caps);
  if (!bytes) {
    free(ptr);
    return nullptr;
  }
  if (wantsPsram(caps)) {
    struct rt_memheap* h = epd_app_psram_heap();
    return h ? rt_memheap_realloc(h, ptr, bytes) : nullptr;  // never spills into SRAM
  }
  return rt_realloc(ptr, bytes);
}

void* allocAligned(size_t alignment, size_t bytes, uint32_t caps) {
  if (alignment <= RT_ALIGN_SIZE) return rawAlloc(bytes, caps);
  if (alignment & (alignment - 1)) return nullptr;
  auto* raw = static_cast<uint8_t*>(rawAlloc(bytes + alignment + 8, caps));
  if (!raw) return nullptr;
  const uintptr_t p = (reinterpret_cast<uintptr_t>(raw) + 8 + alignment - 1) & ~(alignment - 1);
  auto* words = reinterpret_cast<uint32_t*>(p);
  words[-2] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(raw));
  words[-1] = kAlignedMagic;
  return reinterpret_cast<void*>(p);
}

void free(void* ptr) {
  if (!ptr) return;
  auto* words = static_cast<uint32_t*>(ptr);
  if (words[-1] == kAlignedMagic) {
    const uintptr_t raw = words[-2];
    if (raw < reinterpret_cast<uintptr_t>(ptr) && reinterpret_cast<uintptr_t>(ptr) - raw <= 4096 + 8) {
      words[-1] = 0;
      rt_free(reinterpret_cast<void*>(raw));
      return;
    }
  }
  rt_free(ptr);  // RT_USING_MEMHEAP_AS_HEAP: finds the owning memheap (SRAM or PSRAM)
}

HeapStats stats(uint32_t caps) {
  HeapStats s;
  if (g_defaultSpansPsram && defaultOnly(caps)) {
    const HeapStats in = sifli_detail::stats(Internal);
    const HeapStats ps = sifli_detail::stats(Psram);
    s.total = in.total + ps.total;
    s.free = in.free + ps.free;
    s.minFree = in.minFree + ps.minFree;
    s.largest = in.largest > ps.largest ? in.largest : ps.largest;
    return s;
  }
  if (wantsPsram(caps)) {
    struct rt_memheap* h = epd_app_psram_heap();
    if (!h) return s;
    rt_base_t level = rt_hw_interrupt_disable();
    s.total = h->pool_size;
    s.free = h->available_size;
    s.minFree = h->pool_size - h->max_used_size;
    rt_hw_interrupt_enable(level);
    s.largest = largestFree(h, s.free);
    return s;
  }
  rt_uint32_t total = 0, used = 0, maxUsed = 0;
  rt_memory_info(&total, &used, &maxUsed);
  s.total = total;
  s.free = total - used;
  s.minFree = total - maxUsed;
  s.largest = largestFree(systemHeap(), s.free);
  return s;
}

}  // namespace sifli_detail

// --- Arena -------------------------------------------------------------------------------------------
namespace {
struct ArenaImpl {
  struct rt_memheap heap;
  void* block;
};
}  // namespace

bool Arena::create(size_t bytes, uint32_t caps, const char* name) {
  destroy();
  auto* a = static_cast<ArenaImpl*>(rt_malloc(sizeof(ArenaImpl)));
  if (!a) return false;
  memset(a, 0, sizeof(*a));
  a->block = sifli_detail::alloc(bytes, caps);
  if (!a->block || rt_memheap_init(&a->heap, name, a->block, bytes) != RT_EOK) {
    sifli_detail::free(a->block);
    rt_free(a);
    return false;
  }
  impl_ = a;
  return true;
}

void Arena::destroy() {
  if (!impl_) return;
  auto* a = static_cast<ArenaImpl*>(impl_);
  rt_memheap_detach(&a->heap);
  sifli_detail::free(a->block);
  rt_free(a);
  impl_ = nullptr;
}

void* Arena::alloc(size_t bytes) {
  return impl_ ? rt_memheap_alloc(&static_cast<ArenaImpl*>(impl_)->heap, bytes) : nullptr;
}

void* Arena::realloc(void* ptr, size_t bytes) {
  if (!impl_) return nullptr;
  if (!ptr) return alloc(bytes);
  return rt_memheap_realloc(&static_cast<ArenaImpl*>(impl_)->heap, ptr, bytes);
}

void Arena::free(void* ptr) {
  if (ptr) rt_memheap_free(ptr);
}

size_t Arena::capacity() const { return impl_ ? static_cast<ArenaImpl*>(impl_)->heap.pool_size : 0; }

size_t Arena::used() const {
  if (!impl_) return 0;
  const auto& h = static_cast<ArenaImpl*>(impl_)->heap;
  return h.pool_size - h.available_size;
}

size_t Arena::peak() const { return impl_ ? static_cast<ArenaImpl*>(impl_)->heap.max_used_size : 0; }

}  // namespace bobo::mem
