// bobo-sifli SF-GAPS: arduino-esp32 4.0's NetworkServer (libraries/Network) on an lwIP listening socket: the
// server side under arduino-esp32's WebServer (port 80) and links2004's WebSocketsServer (port 81, as WiFiServer).
// Same contract: begin() listens (non-blocking, SO_REUSEADDR), hasClient() accepts one pending connection and keeps
// it for the next accept(), accept() never blocks (an empty NetworkClient when nobody is waiting).
// Implementation: app/gaps/net_server_sifli.cpp.
#pragma once

#include <cstdint>

#include "IPAddress.h"
#include "NetworkClient.h"

class NetworkServer {
 public:
  NetworkServer(uint16_t port = 80, uint8_t maxClients = 4) : port_(port), maxClients_(maxClients) {}
  NetworkServer(const IPAddress& addr, uint16_t port = 80, uint8_t maxClients = 4)
      : addr_(addr), port_(port), maxClients_(maxClients) {}
  ~NetworkServer() { end(); }
  NetworkServer(const NetworkServer&) = delete;
  NetworkServer& operator=(const NetworkServer&) = delete;

  void listenOnLocalhost() {}
  NetworkClient available() { return accept(); }
  NetworkClient accept();
  void begin(uint16_t port = 0);
  void begin(uint16_t port, int reuseEnable);
  void setNoDelay(bool on) { noDelay_ = on; }
  bool getNoDelay() { return noDelay_; }
  bool hasClient();
  void end();
  void close() { end(); }
  void stop() { end(); }
  operator bool() { return listening_; }
  int setTimeout(uint32_t seconds);

 private:
  int fd_ = -1;
  int acceptedFd_ = -1;
  IPAddress addr_;
  uint16_t port_;
  uint8_t maxClients_;
  bool listening_ = false;
  bool noDelay_ = false;
  uint32_t acceptTimeoutS_ = 0;
};
