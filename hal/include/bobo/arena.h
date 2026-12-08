// bobo-hal proposal from bobo-sifli M2 (not yet in feature/26-hal): a private heap carved out of one
// block — the Lua VM heap (1 MiB cap + overhead in PSRAM), freed in one piece, with its own statistics.
// ESP32 backend (later): multi_heap_register / multi_heap_malloc / multi_heap_realloc / multi_heap_free,
// which LuaAppActivity uses directly today. SiFli backend: rt_memheap_init (hal/sifli/mem_backend.cpp).
#pragma once

#include <bobo/mem.h>

#include <cstddef>
#include <cstdint>

namespace bobo::mem {

class Arena {
 public:
  Arena() = default;
  ~Arena() { destroy(); }
  Arena(const Arena&) = delete;
  Arena& operator=(const Arena&) = delete;
  bool create(size_t bytes, uint32_t caps, const char* name);
  void destroy();
  bool ok() const { return impl_ != nullptr; }
  void* alloc(size_t bytes);
  void* realloc(void* ptr, size_t bytes);  // ptr may be null
  void free(void* ptr);
  size_t capacity() const;
  size_t used() const;
  size_t peak() const;

 private:
  void* impl_ = nullptr;
};

}  // namespace bobo::mem
