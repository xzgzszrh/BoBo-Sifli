// bobo-sifli shim (SF-M6): Arduino's Print for BoBo sources that still write through it (Epub.h,
// ArduinoJson serialize targets, HttpDownloader; port step 7). Same member set as
// arduino-esp32's Print for what BoBo calls; formatting through vsnprintf.
#pragma once

#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "WString.h"

#ifndef DEC
#define DEC 10
#define HEX 16
#define OCT 8
#define BIN 2
#endif

class Print;
class Printable {
 public:
  virtual ~Printable() = default;
  virtual size_t printTo(Print& p) const = 0;
};

class Print {
 public:
  virtual ~Print() = default;
  virtual size_t write(uint8_t c) = 0;
  virtual size_t write(const uint8_t* buf, size_t n) {
    size_t done = 0;
    while (n--) {
      if (!write(*buf++)) break;
      ++done;
    }
    return done;
  }
  size_t write(const char* s) { return s ? write(reinterpret_cast<const uint8_t*>(s), strlen(s)) : 0; }
  size_t write(const char* s, size_t n) { return write(reinterpret_cast<const uint8_t*>(s), n); }
  virtual int availableForWrite() { return 0; }
  virtual void flush() {}
  int getWriteError() const { return writeError_; }
  void clearWriteError() { writeError_ = 0; }

  size_t print(const char* s) { return write(s); }
  size_t print(const String& s) { return write(s.c_str(), s.length()); }
  size_t print(const __FlashStringHelper* s) { return write(reinterpret_cast<const char*>(s)); }
  size_t print(char c) { return write(static_cast<uint8_t>(c)); }
  size_t print(const Printable& x) { return x.printTo(*this); }
  size_t print(int v, int base = DEC) { return print(String(v, static_cast<unsigned char>(base))); }
  size_t print(unsigned int v, int base = DEC) { return print(String(v, static_cast<unsigned char>(base))); }
  size_t print(long v, int base = DEC) { return print(String(v, static_cast<unsigned char>(base))); }
  size_t print(unsigned long v, int base = DEC) { return print(String(v, static_cast<unsigned char>(base))); }
  size_t print(long long v, int base = DEC) { return print(String(v, static_cast<unsigned char>(base))); }
  size_t print(unsigned long long v, int base = DEC) {
    return print(String(v, static_cast<unsigned char>(base)));
  }
  size_t print(double v, int digits = 2) { return print(String(v, static_cast<unsigned int>(digits))); }
  template <class T>
  size_t println(const T& v) {
    const size_t n = print(v);
    return n + println();
  }
  size_t println() { return write("\r\n", 2); }
  size_t printf(const char* fmt, ...) __attribute__((format(printf, 2, 3))) {
    char small[128];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(small, sizeof(small), fmt, ap);
    va_end(ap);
    if (n < 0) return 0;
    if (static_cast<size_t>(n) < sizeof(small)) return write(small, static_cast<size_t>(n));
    char* big = new char[static_cast<size_t>(n) + 1];
    va_start(ap, fmt);
    vsnprintf(big, static_cast<size_t>(n) + 1, fmt, ap);
    va_end(ap);
    const size_t w = write(big, static_cast<size_t>(n));
    delete[] big;
    return w;
  }

 protected:
  void setWriteError(int e = 1) { writeError_ = e; }

 private:
  int writeError_ = 0;
};
