// bobo-hal SiFli backend (SF-M6) for <bobo/kv_store.h>: Store = the Preferences shape over the handle
// functions of <bobo/kv.h> (same entries: bool/uchar = u8, ulong = u32, long = i32, long64 = i64,
// ulong64 = u64, string = str, bytes = blob). Every put commits at once and returns the bytes stored (0 =
// failure), like Arduino-ESP32's Preferences. getString returns std::string (c_str(), length(), == / !=
// against a C string), as the interface allows until step 7.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace bobo::storage::kv {

class Store {
 public:
  Store() = default;
  ~Store() { end(); }
  Store(const Store&) = delete;
  Store& operator=(const Store&) = delete;

  bool begin(const char* ns, bool readOnly = false) {
    end();
    if (open(ns, readOnly ? ReadOnly : ReadWrite, &h_) != kOk) return false;
    open_ = true;
    readOnly_ = readOnly;
    return true;
  }
  void end() {
    if (open_) close(h_);
    open_ = false;
  }
  bool isKey(const char* key) { return open_ && sifli::isKey(h_, key); }
  bool remove(const char* key) { return open_ && !readOnly_ && erase_key(h_, key) == kOk && commit(h_) == kOk; }
  bool clear() { return open_ && !readOnly_ && erase_all(h_) == kOk && commit(h_) == kOk; }

  bool getBool(const char* key, bool def = false) { return getUChar(key, def ? 1 : 0) != 0; }
  size_t putBool(const char* key, bool v) { return putUChar(key, v ? 1 : 0); }
  uint8_t getUChar(const char* key, uint8_t def = 0) { return get(key, def, sifli::Type::U8); }
  size_t putUChar(const char* key, uint8_t v) { return put(key, v, sifli::Type::U8); }
  int8_t getChar(const char* key, int8_t def = 0) { return get(key, def, sifli::Type::I8); }
  size_t putChar(const char* key, int8_t v) { return put(key, v, sifli::Type::I8); }
  uint16_t getUShort(const char* key, uint16_t def = 0) { return get(key, def, sifli::Type::U16); }
  size_t putUShort(const char* key, uint16_t v) { return put(key, v, sifli::Type::U16); }
  int16_t getShort(const char* key, int16_t def = 0) { return get(key, def, sifli::Type::I16); }
  size_t putShort(const char* key, int16_t v) { return put(key, v, sifli::Type::I16); }
  uint32_t getULong(const char* key, uint32_t def = 0) { return get(key, def, sifli::Type::U32); }
  size_t putULong(const char* key, uint32_t v) { return put(key, v, sifli::Type::U32); }
  int32_t getLong(const char* key, int32_t def = 0) { return get(key, def, sifli::Type::I32); }
  size_t putLong(const char* key, int32_t v) { return put(key, v, sifli::Type::I32); }
  uint32_t getUInt(const char* key, uint32_t def = 0) { return get(key, def, sifli::Type::U32); }
  size_t putUInt(const char* key, uint32_t v) { return put(key, v, sifli::Type::U32); }
  int32_t getInt(const char* key, int32_t def = 0) { return get(key, def, sifli::Type::I32); }
  size_t putInt(const char* key, int32_t v) { return put(key, v, sifli::Type::I32); }
  int64_t getLong64(const char* key, int64_t def = 0) { return get(key, def, sifli::Type::I64); }
  size_t putLong64(const char* key, int64_t v) { return put(key, v, sifli::Type::I64); }
  uint64_t getULong64(const char* key, uint64_t def = 0) { return get(key, def, sifli::Type::U64); }
  size_t putULong64(const char* key, uint64_t v) { return put(key, v, sifli::Type::U64); }

  std::string getString(const char* key, const char* def = "") {
    size_t n = 0;
    if (open_ && get_str(h_, key, nullptr, &n) == kOk && n > 0) {
      std::string s(n, '\0');
      if (get_str(h_, key, &s[0], &n) == kOk) {
        s.resize(n ? n - 1 : 0);
        return s;
      }
    }
    return def ? std::string(def) : std::string();
  }
  size_t getString(const char* key, char* out, size_t maxLen) {
    size_t n = maxLen;
    return open_ && out && get_str(h_, key, out, &n) == kOk ? n : 0;
  }
  size_t putString(const char* key, const char* value) {
    if (!open_ || readOnly_ || !value) return 0;
    return set_str(h_, key, value) == kOk && commit(h_) == kOk ? __builtin_strlen(value) : 0;
  }
  size_t putString(const char* key, const std::string& value) { return putString(key, value.c_str()); }
  size_t getBytesLength(const char* key) {
    size_t n = 0;
    return open_ && get_blob(h_, key, nullptr, &n) == kOk ? n : 0;
  }
  size_t getBytes(const char* key, void* out, size_t maxLen) {
    size_t n = maxLen;
    return open_ && out && get_blob(h_, key, out, &n) == kOk ? n : 0;
  }
  size_t putBytes(const char* key, const void* value, size_t len) {
    if (!open_ || readOnly_) return 0;
    return set_blob(h_, key, value, len) == kOk && commit(h_) == kOk ? len : 0;
  }

 private:
  template <class T>
  T get(const char* key, T def, sifli::Type type) {
    T v{};
    size_t n = sizeof(T);
    return open_ && sifli::get(h_, key, type, &v, &n) == kOk ? v : def;
  }
  template <class T>
  size_t put(const char* key, T v, sifli::Type type) {
    if (!open_ || readOnly_) return 0;
    return sifli::set(h_, key, type, &v, sizeof(T)) == kOk && commit(h_) == kOk ? sizeof(T) : 0;
  }
  Handle h_ = 0;
  bool open_ = false;
  bool readOnly_ = false;
};

}  // namespace bobo::storage::kv
