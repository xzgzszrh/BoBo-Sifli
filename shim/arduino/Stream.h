// bobo-sifli shim (SF-M6): Arduino's Stream (ArduinoJson reader sources, HttpDownloader; step 7).
#pragma once

#include "Print.h"

class Stream : public Print {
 public:
  virtual int available() = 0;
  virtual int read() = 0;
  virtual int peek() = 0;
  virtual size_t readBytes(char* buf, size_t n) {
    size_t got = 0;
    while (got < n) {
      const int c = read();
      if (c < 0) break;
      buf[got++] = static_cast<char>(c);
    }
    return got;
  }
  size_t readBytes(uint8_t* buf, size_t n) { return readBytes(reinterpret_cast<char*>(buf), n); }
  String readString() {
    String s;
    int c;
    while ((c = read()) >= 0) s += static_cast<char>(c);
    return s;
  }
  String readStringUntil(char term) {
    String s;
    int c;
    while ((c = read()) >= 0 && c != term) s += static_cast<char>(c);
    return s;
  }
  void setTimeout(unsigned long ms) { timeout_ = ms; }
  unsigned long getTimeout() const { return timeout_; }

 protected:
  unsigned long timeout_ = 1000;
};
