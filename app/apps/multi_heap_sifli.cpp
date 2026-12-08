// bobo-sifli STEP9: <multi_heap.h> (shim/apps) on RT-Thread rt_memheap - see the header for why the heap object is
// unlinked from the kernel's object lists. Statistics for bobo_apps stat (the last registered arena).
//
// 2.5.5 (LUA1): multi_heap_create_split(). LuaAppActivity's VM heap is 1 MiB + 192 KiB taken as ONE PSRAM block
// (feature/port). On a board that has run for a while that block is often not there: v1945 after 6 h with the 完整版
// system font had 2.4 MB of PSRAM free but no piece above 715,744 B, and every store light app (ink-* 2.0.1) failed
// with "[LUA] ink-2048: no memory (source 42725, arena 0x0)" - the user's "Lua 轻应用打不开". The VM never needs a
// single allocation anywhere near that size (its biggest are tables / strings of a few KiB to tens of KiB), so the
// split heap takes the whole block when it can and otherwise the largest free pieces in turn (each >= 128 KiB, at most
// four). malloc tries the pieces in order; realloc grows in place in the owning piece, else moves the block to another
// piece. The VM's own heap cap (1 MiB, BoboLua) is unchanged.
#include "multi_heap_sifli.h"

#include <bobo/mem.h>
#include <multi_heap.h>
#include <rthw.h>

#include <cstdint>
#include <cstring>

namespace bobo::app_sifli {
// The most recent light-app arena (bobo_apps stat; LuaAppActivity has one at a time).
volatile sifli_multi_heap* g_lastArena = nullptr;
volatile size_t g_lastArenaPool = 0;
// Test hook (bobo_apps split <KB>): > 0 = never take the whole block, pieces of at most this many bytes - the split
// path on a board whose PSRAM is still whole. 0 = normal.
volatile size_t g_luaSplitTestMax = 0;
}  // namespace bobo::app_sifli

namespace {
constexpr size_t kMinPiece = 128 * 1024;  // a piece smaller than this is not worth a heap of its own
constexpr size_t kLastPiece = 16 * 1024;  // the remainder piece is rounded up to at least this
constexpr uintptr_t kItem = RT_ALIGN(sizeof(struct rt_memheap_item), RT_ALIGN_SIZE);  // memheap.c RT_MEMHEAP_SIZE

// An rt_memheap at the (8-byte aligned) start of [start, start + size), taken off the kernel object lists.
sifli_multi_heap* place(void* start, size_t size) {
  const uintptr_t base = reinterpret_cast<uintptr_t>(start);
  const uintptr_t p = (base + 7u) & ~uintptr_t{7};
  const size_t head = (sizeof(sifli_multi_heap) + 7u) & ~size_t{7};
  if (!start || size < (p - base) + head + 4096) return nullptr;
  auto* h = reinterpret_cast<sifli_multi_heap*>(p);
  if (rt_memheap_init(&h->heap, "luaheap", reinterpret_cast<void*>(p + head), size - (p - base) - head) != RT_EOK)
    return nullptr;
  // Off the object container lists (heap + its lock): the owner frees the block without a detach call. The objects
  // keep their type, so rt_memheap_* (which assert it) and rt_sem_take/release work as before.
  const rt_base_t level = rt_hw_interrupt_disable();
  rt_list_remove(&h->heap.parent.list);
  rt_list_remove(&h->heap.lock.parent.parent.list);
  rt_hw_interrupt_enable(level);
  h->next = nullptr;
  h->block = nullptr;
  return h;
}

sifli_multi_heap* owner(multi_heap_handle_t heap, const void* p) {
  const uintptr_t u = reinterpret_cast<uintptr_t>(p);
  for (sifli_multi_heap* h = heap; h; h = h->next) {
    const uintptr_t s = reinterpret_cast<uintptr_t>(h->heap.start_addr);
    if (u >= s && u < s + h->heap.pool_size) return h;
  }
  return nullptr;
}

void noteArena(sifli_multi_heap* h) {
  size_t pool = 0;
  for (sifli_multi_heap* x = h; x; x = x->next) pool += x->heap.pool_size;
  bobo::app_sifli::g_lastArena = h;
  bobo::app_sifli::g_lastArenaPool = pool;
}
}  // namespace

multi_heap_handle_t multi_heap_register(void* start, size_t size) {
  sifli_multi_heap* h = place(start, size);
  if (h) noteArena(h);
  return h;
}

multi_heap_handle_t multi_heap_create_split(size_t bytes) {
  sifli_multi_heap* first = nullptr;
  sifli_multi_heap** link = &first;
  size_t want = bytes;
  int pieces = 0;
  const size_t testMax = bobo::app_sifli::g_luaSplitTestMax;
  while (want > 0 && pieces < kMultiHeapPieces) {
    size_t take = want < kLastPiece ? kLastPiece : want;
    if (testMax && take > testMax) take = testMax;
    void* block = bobo::mem::alloc(take, bobo::mem::Psram | bobo::mem::Byte);
    if (!block) {
      // Not in one piece: the largest free piece (less its heap-item header), if it is worth a heap.
      const size_t largest = bobo::mem::largest_free_block(bobo::mem::Psram);
      if (largest < kMinPiece + 64) break;
      take = (largest - 64) & ~size_t{7};
      if (take > want) take = want;
      block = bobo::mem::alloc(take, bobo::mem::Psram | bobo::mem::Byte);
      if (!block) break;
    }
    sifli_multi_heap* h = place(block, take);
    if (!h) {
      bobo::mem::free(block);
      break;
    }
    h->block = block;
    *link = h;
    link = &h->next;
    ++pieces;
    want = take >= want ? 0 : want - take;
  }
  if (want > 0) {
    rt_kprintf("BOBO_LUAHEAP split %u B: FAILED (%d piece(s), %u B short, PSRAM largest %u)\n",
               static_cast<unsigned>(bytes), pieces, static_cast<unsigned>(want),
               static_cast<unsigned>(bobo::mem::largest_free_block(bobo::mem::Psram)));
    multi_heap_destroy_split(first);
    return nullptr;
  }
  rt_kprintf("BOBO_LUAHEAP split %u B: %d piece(s)", static_cast<unsigned>(bytes), pieces);
  for (sifli_multi_heap* h = first; h; h = h->next) rt_kprintf(" %u", static_cast<unsigned>(h->heap.pool_size));
  rt_kprintf("\n");
  noteArena(first);
  return first;
}

void multi_heap_destroy_split(multi_heap_handle_t heap) {
  if (bobo::app_sifli::g_lastArena == heap) {
    bobo::app_sifli::g_lastArena = nullptr;
    bobo::app_sifli::g_lastArenaPool = 0;
  }
  while (heap) {
    sifli_multi_heap* next = heap->next;
    void* block = heap->block;  // the piece's heap object lives inside its block: read it first
    heap = next;
    if (block) bobo::mem::free(block);
  }
}

void* multi_heap_malloc(multi_heap_handle_t heap, size_t size) {
  for (sifli_multi_heap* h = heap; h; h = h->next)
    if (void* p = rt_memheap_alloc(&h->heap, size)) return p;
  return nullptr;
}

void* multi_heap_realloc(multi_heap_handle_t heap, void* p, size_t size) {
  if (!heap) return nullptr;
  if (!p) return multi_heap_malloc(heap, size);
  sifli_multi_heap* own = owner(heap, p);
  if (!own) return nullptr;  // not from this heap: the caller keeps its block
  if (void* q = rt_memheap_realloc(&own->heap, p, size)) return q;
  if (size == 0) return nullptr;  // rt_memheap_realloc freed it
  // The owning piece has no room (a shrink never fails, so this is a growth): move the block to another piece.
  const auto* item = reinterpret_cast<const struct rt_memheap_item*>(static_cast<const uint8_t*>(p) - kItem);
  const size_t old = reinterpret_cast<uintptr_t>(item->next) - reinterpret_cast<uintptr_t>(item) - kItem;
  for (sifli_multi_heap* h = heap; h; h = h->next) {
    if (h == own) continue;
    if (void* q = rt_memheap_alloc(&h->heap, size)) {
      memcpy(q, p, old < size ? old : size);
      rt_memheap_free(p);
      return q;
    }
  }
  return nullptr;
}

void multi_heap_free(multi_heap_handle_t heap, void* p) {
  if (heap && p) rt_memheap_free(p);  // the block's header names its own piece
}

size_t multi_heap_free_size(multi_heap_handle_t heap) {
  size_t n = 0;
  for (sifli_multi_heap* h = heap; h; h = h->next) n += h->heap.available_size;
  return n;
}

size_t multi_heap_minimum_free_size(multi_heap_handle_t heap) {
  size_t n = 0;
  for (sifli_multi_heap* h = heap; h; h = h->next) n += h->heap.pool_size - h->heap.max_used_size;
  return n;
}
