// bobo-sifli: the object behind shim/apps <multi_heap.h>'s handle (app/apps/multi_heap_sifli.cpp), shared with the
// bobo_apps console (apps_sifli.cpp: bobo_apps stat). One piece = one RT-Thread rt_memheap placed at the start of its
// PSRAM block. A multi_heap_register()ed heap is one piece over the caller's block; a multi_heap_create_split() heap
// (2.5.5 LUA1) is up to kMultiHeapPieces pieces, each over a block of its own that the heap owns.
#pragma once

#include <rtthread.h>

#include <cstddef>

constexpr int kMultiHeapPieces = 4;

struct sifli_multi_heap {
  struct rt_memheap heap;
  struct sifli_multi_heap* next;  // the next piece of a split heap, else null
  void* block;                    // the PSRAM block a split heap's piece owns (freed by multi_heap_destroy_split)
};
