// bobo-sifli SF-GAPS: arduino-esp32 4.0's HashBuilder (cores/esp32/HashBuilder.h) - the interface of MD5Builder and
// SHA1Builder that arduino-esp32's WebServer (digest/basic auth), KOReader sync (document id) and the WeRead
// compatibility sync call. Same members and hex conventions (lowercase). Implementation:
// app/gaps/hash_builder_sifli.cpp.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "Stream.h"
#include "WString.h"

class HashBuilder {
 public:
  virtual ~HashBuilder() = default;
  virtual void begin() = 0;
  virtual void add(const uint8_t* data, size_t len) = 0;
  void add(const char* data) { add(reinterpret_cast<const uint8_t*>(data), strlen(data)); }
  void add(const String& data) { add(data.c_str()); }
  void addHexString(const char* data);
  void addHexString(const String& data) { addHexString(data.c_str()); }
  virtual bool addStream(Stream& stream, const size_t maxLen);
  virtual void calculate() = 0;
  virtual void getBytes(uint8_t* output) = 0;
  virtual void getChars(char* output) = 0;
  virtual String toString() = 0;
  virtual size_t getHashSize() = 0;

  static void bytes2hex(char* out, size_t maxLen, const uint8_t* data, size_t len);
  static String bytes2hex(const uint8_t* data, size_t len);
  static size_t hex2bytes(uint8_t* out, size_t maxLen, const char* in);
  static size_t hex2bytes(uint8_t* out, size_t maxLen, const String& in) { return hex2bytes(out, maxLen, in.c_str()); }
};
