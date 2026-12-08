// bobo-sifli STEP9 shim: ESP-IDF's <multi_heap.h> for LuaAppActivity (feature/port, unchanged), which carves the
// Lua VM's heap out of one PSRAM block with multi_heap_register() and later frees the block with bobo::mem::free()
// - no deregistration call. SiFli: an RT-Thread rt_memheap placed at the start of that block and taken OFF the kernel
// object lists right after rt_memheap_init (app/apps/multi_heap_sifli.cpp), so freeing the block leaves nothing
// behind; it is never linked to the system heap either (rt_malloc never lands in a Lua arena).
#pragma once

#include <cstddef>

struct sifli_multi_heap;
typedef struct sifli_multi_heap* multi_heap_handle_t;

multi_heap_handle_t multi_heap_register(void* start, size_t size);
// SiFli only (2.5.5 LUA1, LuaAppActivity): a heap of `bytes` in up to four PSRAM pieces when one
// block that size is not free; the heap owns its blocks - free it with multi_heap_destroy_split(), not bobo::mem::free.
multi_heap_handle_t multi_heap_create_split(size_t bytes);
void multi_heap_destroy_split(multi_heap_handle_t heap);
void* multi_heap_malloc(multi_heap_handle_t heap, size_t size);
void* multi_heap_realloc(multi_heap_handle_t heap, void* p, size_t size);
void multi_heap_free(multi_heap_handle_t heap, void* p);
size_t multi_heap_free_size(multi_heap_handle_t heap);
size_t multi_heap_minimum_free_size(multi_heap_handle_t heap);
