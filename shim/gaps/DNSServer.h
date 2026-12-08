// bobo-sifli SF-GAPS: arduino-esp32 4.0's DNSServer (libraries/DNSServer) for the 传输 hotspot's captive portal
// (CrossPointWebServerActivity: setErrorReplyCode(NoError), start(53, "*", apIP), processNextRequest(), stop()).
// Same public API and answers (captive mode: every A query -> resolvedIP; other types: NoError, no answer; a named
// domain that does not match -> the error reply code). arduino-esp32 answers from AsyncUDP's callback; SiFli has no
// AsyncUDP, so the socket is non-blocking and processNextRequest() - which the activity calls on every loop pass,
// as the old arduino-esp32 API required - answers what has arrived. app/gaps/dns_server_sifli.cpp.
#pragma once

#include <cstdint>

#include "IPAddress.h"
#include "WString.h"

#define DNS_DEFAULT_TTL 60
#define DNS_DEFAULT_PORT 53

enum class DNSReplyCode : uint16_t {
  NoError = 0,
  FormError = 1,
  ServerFailure = 2,
  NonExistentDomain = 3,
  NotImplemented = 4,
  Refused = 5,
  YXDomain = 6,
  YXRRSet = 7,
  NXRRSet = 8
};

class DNSServer {
 public:
  DNSServer() = default;
  explicit DNSServer(const String& domainName) : domainName_(domainName) {}
  ~DNSServer() { stop(); }
  DNSServer(const DNSServer&) = delete;
  DNSServer& operator=(const DNSServer&) = delete;

  void processNextRequest();
  void setErrorReplyCode(const DNSReplyCode& replyCode) { errorReplyCode_ = replyCode; }
  void setTTL(const uint32_t& ttl) { ttl_ = ttl; }
  bool start();
  bool start(uint16_t port, const String& domainName, const IPAddress& resolvedIP);
  void stop();
  bool isCaptive() const { return domainName_.isEmpty(); }
  bool isUp() { return fd_ >= 0; }

 private:
  int fd_ = -1;
  uint16_t port_ = DNS_DEFAULT_PORT;
  uint32_t ttl_ = DNS_DEFAULT_TTL;
  DNSReplyCode errorReplyCode_ = DNSReplyCode::NonExistentDomain;
  String domainName_;
  IPAddress resolvedIP_;
};
