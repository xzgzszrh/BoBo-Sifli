// bobo-sifli shim (SF-M6): arduino-esp32's base64::encode (ObfuscationUtils), standard alphabet with padding.
#pragma once
#include <cstddef>
#include <cstdint>

#include "WString.h"

class base64 {
 public:
  static String encode(const uint8_t* data, size_t length) {
    static const char kAbc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    String out;
    out.reserve(static_cast<unsigned>((length + 2) / 3 * 4));
    for (size_t i = 0; i < length; i += 3) {
      const uint32_t b = (static_cast<uint32_t>(data[i]) << 16) | (i + 1 < length ? data[i + 1] << 8 : 0) |
                         (i + 2 < length ? data[i + 2] : 0);
      out += kAbc[(b >> 18) & 63];
      out += kAbc[(b >> 12) & 63];
      out += i + 1 < length ? kAbc[(b >> 6) & 63] : '=';
      out += i + 2 < length ? kAbc[b & 63] : '=';
    }
    return out;
  }
  static String encode(const String& text) { return encode(reinterpret_cast<const uint8_t*>(text.c_str()), text.length()); }
};
