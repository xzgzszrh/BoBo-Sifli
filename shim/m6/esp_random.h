// bobo-sifli shim (SF-M6): esp_random / esp_fill_random on bobo::sys::random64 (TRNG + timer mix).
#pragma once

#include <bobo/sys.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

inline uint32_t esp_random() { return static_cast<uint32_t>(bobo::sys::random64()); }
inline void esp_fill_random(void* buf, size_t len) {
  uint8_t* p = static_cast<uint8_t*>(buf);
  while (len) {
    const uint64_t r = bobo::sys::random64();
    const size_t n = len < 8 ? len : 8;
    memcpy(p, &r, n);
    p += n;
    len -= n;
  }
}
