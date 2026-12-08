// bobo-sifli shim (SF-NET): Arduino's Client (a Stream with a connection), the base of WiFiClient and of
// freeink::SecureClient (SecureNet, compiled unchanged).
#pragma once

#include <cstddef>
#include <cstdint>

#include "IPAddress.h"
#include "Stream.h"

class Client : public Stream {
 public:
  using Print::write;
  virtual int connect(IPAddress ip, uint16_t port) = 0;
  virtual int connect(const char* host, uint16_t port) = 0;
  size_t write(uint8_t b) override = 0;
  size_t write(const uint8_t* buf, size_t size) override = 0;
  int available() override = 0;
  int read() override = 0;
  virtual int read(uint8_t* buf, size_t size) = 0;
  int peek() override = 0;
  void flush() override = 0;
  virtual void stop() = 0;
  virtual uint8_t connected() = 0;
  virtual operator bool() = 0;
};
