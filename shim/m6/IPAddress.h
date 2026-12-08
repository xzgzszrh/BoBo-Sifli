// bobo-sifli shim (SF-M6, SF-NET): arduino-esp32's IPAddress (IPv4 only on SiFli: NETDEV_IPV6 is off).
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "WString.h"

class IPAddress {
 public:
  IPAddress() = default;
  IPAddress(uint8_t a, uint8_t b, uint8_t c, uint8_t d) : v_{a, b, c, d} {}
  // Network byte order in memory, like Arduino (lwIP's ip4_addr_t.addr).
  IPAddress(uint32_t v) { memcpy(v_, &v, 4); }
  operator uint32_t() const {
    uint32_t v;
    memcpy(&v, v_, 4);
    return v;
  }
  uint8_t operator[](int i) const { return v_[i & 3]; }
  uint8_t& operator[](int i) { return v_[i & 3]; }
  String toString() const {
    char b[16];
    snprintf(b, sizeof(b), "%u.%u.%u.%u", v_[0], v_[1], v_[2], v_[3]);
    return String(b);
  }
  bool fromString(const char* s) {
    unsigned a, b, c, d;
    char tail;
    if (!s || sscanf(s, "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4 || a > 255 || b > 255 || c > 255 || d > 255)
      return false;
    v_[0] = static_cast<uint8_t>(a);
    v_[1] = static_cast<uint8_t>(b);
    v_[2] = static_cast<uint8_t>(c);
    v_[3] = static_cast<uint8_t>(d);
    return true;
  }
  bool operator==(const IPAddress& o) const { return memcmp(v_, o.v_, 4) == 0; }
  bool operator!=(const IPAddress& o) const { return !(*this == o); }

 private:
  uint8_t v_[4] = {0, 0, 0, 0};
};
#ifndef INADDR_NONE
#define INADDR_NONE IPAddress()
#endif
