// bobo-hal SiFli backend (SF-M6) for <bobo/kv.h>: one-line forwarders to hal/sifli/kv_backend.cpp.
// Store: the internal LittleFS (the 128 KiB "settings" partition, mounted on "/"), one file per namespace
// /kv/<ns>.kv; commit() writes /kv/<ns>.tmp and renames it over the old file (LittleFS rename is atomic).
// NVS semantics as lib/bobo-hal/host/bobo_hal_host.cpp: read-only open of a missing namespace = kNotFound,
// a typed read of a key stored with another type fails (TYPE_MISMATCH), writes are visible to every handle
// at once and durable after commit().
#pragma once

#include <cstddef>
#include <cstdint>

namespace bobo::storage::kv {
namespace sifli {
enum class Type : uint8_t { U8 = 0x01, I8 = 0x11, U16 = 0x02, I16 = 0x12, U32 = 0x04, I32 = 0x14, U64 = 0x08,
                            I64 = 0x18, Str = 0x21, Blob = 0x42 };  // NVS item type codes
Err open(const char* ns, Mode mode, Handle* out);
void close(Handle h);
Err commit(Handle h);
Err get(Handle h, const char* key, Type type, void* out, size_t* length);
Err set(Handle h, const char* key, Type type, const void* value, size_t length);
Err eraseKey(Handle h, const char* key);
Err eraseAll(Handle h);
bool isKey(Handle h, const char* key);
const char* errName(Err e);
}  // namespace sifli

#define BOBO_KV_SCALAR(name, T, tag)                                                     \
  BOBO_INLINE Err get_##name(Handle h, const char* key, T* out) {                        \
    size_t n = sizeof(T);                                                                \
    return sifli::get(h, key, sifli::Type::tag, out, &n);                                \
  }                                                                                      \
  BOBO_INLINE Err set_##name(Handle h, const char* key, T value) {                       \
    return sifli::set(h, key, sifli::Type::tag, &value, sizeof(T));                      \
  }
BOBO_KV_SCALAR(u8, uint8_t, U8)
BOBO_KV_SCALAR(i8, int8_t, I8)
BOBO_KV_SCALAR(u16, uint16_t, U16)
BOBO_KV_SCALAR(i16, int16_t, I16)
BOBO_KV_SCALAR(u32, uint32_t, U32)
BOBO_KV_SCALAR(i32, int32_t, I32)
BOBO_KV_SCALAR(u64, uint64_t, U64)
BOBO_KV_SCALAR(i64, int64_t, I64)
#undef BOBO_KV_SCALAR

BOBO_INLINE Err open(const char* ns, Mode mode, Handle* out) { return sifli::open(ns, mode, out); }
BOBO_INLINE void close(Handle h) { sifli::close(h); }
BOBO_INLINE Err commit(Handle h) { return sifli::commit(h); }
BOBO_INLINE Err get_str(Handle h, const char* key, char* out, size_t* length) {
  return sifli::get(h, key, sifli::Type::Str, out, length);
}
BOBO_INLINE Err set_str(Handle h, const char* key, const char* value) {
  return sifli::set(h, key, sifli::Type::Str, value, __builtin_strlen(value) + 1);
}
BOBO_INLINE Err get_blob(Handle h, const char* key, void* out, size_t* length) {
  return sifli::get(h, key, sifli::Type::Blob, out, length);
}
BOBO_INLINE Err set_blob(Handle h, const char* key, const void* value, size_t length) {
  return sifli::set(h, key, sifli::Type::Blob, value, length);
}
BOBO_INLINE Err erase_key(Handle h, const char* key) { return sifli::eraseKey(h, key); }
BOBO_INLINE Err erase_all(Handle h) { return sifli::eraseAll(h); }
BOBO_INLINE const char* errName(Err e) { return sifli::errName(e); }

}  // namespace bobo::storage::kv
