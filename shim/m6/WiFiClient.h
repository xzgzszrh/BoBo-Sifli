// bobo-sifli shim (SF-NET): arduino-esp32's WiFiClient (NetworkClient) on an lwIP TCP socket - the plain
// transport under SecureNet's SecureHttpClient (http:// URLs) and the socket the TLS client runs on.
// Implementation: app/net/wifi_client_sifli.cpp. IPv4 (the station has no IPv6), connect with a timeout
// (non-blocking connect + select), reads never block: available() is the socket's FIONREAD.
#pragma once

#include <cstddef>
#include <cstdint>

#include "Client.h"

class WiFiClient : public Client {
 public:
  WiFiClient() = default;
  ~WiFiClient() override;
  WiFiClient(const WiFiClient&) = delete;
  WiFiClient& operator=(const WiFiClient&) = delete;

  using Print::write;
  int connect(IPAddress ip, uint16_t port) override;
  int connect(const char* host, uint16_t port) override;
  int connect(IPAddress ip, uint16_t port, int32_t timeoutMs);
  int connect(const char* host, uint16_t port, int32_t timeoutMs);
  size_t write(uint8_t b) override { return write(&b, 1); }
  size_t write(const uint8_t* buf, size_t size) override;
  int available() override;
  int read() override;
  int read(uint8_t* buf, size_t size) override;
  int peek() override;
  void flush() override {}
  void stop() override;
  uint8_t connected() override;
  operator bool() override { return connected(); }

  // arduino-esp32: connect() waits this long for the TCP handshake (ms).
  void setConnectionTimeout(uint32_t ms) { connectTimeoutMs_ = ms; }
  int setNoDelay(bool on);
  // The lwIP socket (-1 when closed); SecureClient runs mbedTLS on it.
  int fd() const { return fd_; }
  IPAddress remoteIP() const;
  uint16_t remotePort() const;

 private:
  int fd_ = -1;
  int peeked_ = -1;
  bool eof_ = false;
  uint32_t connectTimeoutMs_ = 3000;
};
