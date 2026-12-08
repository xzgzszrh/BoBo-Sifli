// bobo-sifli SF-GAPS: arduino-esp32 4.0's NetworkClient (libraries/Network) for the LAN file-transfer server - the
// connection type arduino-esp32's WebServer and links2004's WebSocketsServer (both compiled unchanged on SiFli,
// third_party/) hand requests through. Same contract as arduino-esp32's:
//   - copies share one lwIP socket (arduino-esp32: shared_ptr<NetworkClientSocketHandle>); stop() closes it for every
//     copy, otherwise it closes when the last copy goes;
//   - reads never block (available() = FIONREAD); readBytes()/readStringUntil() wait up to getTimeout() for each byte,
//     as Arduino's Stream does (the SiFli Stream shim does not wait: SF-NET's outbound clients poll themselves);
//   - write() blocks until the bytes are queued or getTimeout() passes without progress (SO_SNDTIMEO).
// IPv4 only (NETDEV_IPV6 is off). Implementation: app/gaps/net_server_sifli.cpp. SF-NET's WiFiClient (outbound
// HTTP/TLS) is a separate class and unchanged.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

#include "Arduino.h"
#include "Client.h"
#include "IPAddress.h"

class NetworkClient : public Client {
 public:
  NetworkClient();
  explicit NetworkClient(int fd);  // adopts a connected socket (NetworkServer::accept)
  NetworkClient(const NetworkClient&) = default;
  NetworkClient& operator=(const NetworkClient&) = default;
  NetworkClient(NetworkClient&&) noexcept = default;
  NetworkClient& operator=(NetworkClient&&) noexcept = default;
  ~NetworkClient() override;

  int connect(IPAddress ip, uint16_t port) override;
  int connect(const char* host, uint16_t port) override;
  int connect(IPAddress ip, uint16_t port, int32_t timeoutMs);
  int connect(const char* host, uint16_t port, int32_t timeoutMs);

  using Print::write;
  size_t write(uint8_t b) override { return write(&b, 1); }
  size_t write(const uint8_t* buf, size_t size) override;
  size_t write_P(const char* buf, size_t size) { return write(reinterpret_cast<const uint8_t*>(buf), size); }
  size_t write(Stream& stream);
  size_t write(Stream& stream, size_t length);

  int available() override;
  int read() override;
  int read(uint8_t* buf, size_t size) override;
  size_t readBytes(char* buf, size_t n) override;
  size_t readBytes(uint8_t* buf, size_t n) { return readBytes(reinterpret_cast<char*>(buf), n); }
  String readStringUntil(char terminator);
  int peek() override;
  void flush() override {}
  void clear();  // drop what has arrived and not been read
  void stop() override;
  uint8_t connected() override;
  operator bool() override { return connected() != 0; }
  bool operator==(const bool value) { return bool(*this) == value; }
  bool operator!=(const bool value) { return bool(*this) != value; }
  bool operator==(const NetworkClient& o) const { return h_ == o.h_; }
  bool operator!=(const NetworkClient& o) const { return h_ != o.h_; }

  void setSSE(bool sse) { sse_ = sse; }
  bool isSSE() { return sse_; }
  int fd() const;
  int setNoDelay(bool on);
  void setConnectionTimeout(uint32_t ms) { connectTimeoutMs_ = ms; }
  IPAddress remoteIP() const;
  uint16_t remotePort() const;
  IPAddress localIP() const;
  uint16_t localPort() const;

  struct Handle;

 private:
  int timedRead();
  std::shared_ptr<Handle> h_;
  bool sse_ = false;
  uint32_t connectTimeoutMs_ = 3000;
};
