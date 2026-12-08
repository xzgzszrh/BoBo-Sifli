// bobo-sifli SF-GAPS: arduino-esp32's DNSServer (shim/gaps/DNSServer.h) on a non-blocking lwIP UDP socket.
// Answers like arduino-esp32 4.0's DNSServer.cpp: one question per query; QR=1, AA=1, RA=0, the question echoed;
// captive mode (domain "*" or empty) or a matching name (case-insensitive, "www." dropped): A/IN -> one A record
// with resolvedIP, any other type -> NoError without answers; a name that does not match -> errorReplyCode.
#include <DNSServer.h>

#include <rtthread.h>

#include <cctype>
#include <cerrno>
#include <cstring>

#include "../net/lwip_sockets.h"

namespace {
constexpr size_t kHeader = 12;

uint16_t be16(const uint8_t* p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }
void put16(uint8_t* p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v >> 8);
  p[1] = static_cast<uint8_t>(v);
}

// The labels of the question as "a.b.c" (lowercase, without a leading "www."); qnameEnd = offset after the name.
bool questionName(const uint8_t* m, size_t len, String& name, size_t& qnameEnd) {
  size_t o = kHeader;
  name = "";
  while (o < len) {
    const uint8_t l = m[o++];
    if (l == 0) {
      qnameEnd = o;
      if (name.startsWith("www.")) name = name.substring(4);
      return true;
    }
    if ((l & 0xC0) || o + l > len) return false;  // no compression in a question
    if (name.length()) name += '.';
    for (uint8_t i = 0; i < l; ++i) name += static_cast<char>(tolower(m[o + i]));
    o += l;
  }
  return false;
}
}  // namespace

bool DNSServer::start() { return start(port_, domainName_.isEmpty() ? String("*") : domainName_, resolvedIP_); }

bool DNSServer::start(uint16_t port, const String& domainName, const IPAddress& resolvedIP) {
  stop();
  port_ = port;
  resolvedIP_ = resolvedIP;
  domainName_ = domainName == "*" ? String("") : domainName;
  domainName_.toLowerCase();
  if (domainName_.startsWith("www.")) domainName_ = domainName_.substring(4);
  if (static_cast<uint32_t>(resolvedIP_) == 0) return false;
  fd_ = lwip_socket(AF_INET, SOCK_DGRAM, 0);
  if (fd_ < 0) return false;
  struct sockaddr_in sa;
  memset(&sa, 0, sizeof(sa));
  sa.sin_family = AF_INET;
  sa.sin_port = lwip_htons(port_);
  sa.sin_addr.s_addr = 0;
  if (lwip_bind(fd_, reinterpret_cast<struct sockaddr*>(&sa), sizeof(sa)) < 0) {
    rt_kprintf("BOBO_GAPS dns bind %u failed (%d)\n", static_cast<unsigned>(port_), errno);
    lwip_close(fd_);
    fd_ = -1;
    return false;
  }
  int nb = 1;
  lwip_ioctl(fd_, FIONBIO, &nb);
  return true;
}

void DNSServer::stop() {
  if (fd_ >= 0) lwip_close(fd_);
  fd_ = -1;
}

void DNSServer::processNextRequest() {
  if (fd_ < 0) return;
  uint8_t m[512];
  for (int round = 0; round < 4; ++round) {  // drain a few queries per loop pass
    struct sockaddr_in from;
    socklen_t fromLen = sizeof(from);
    const int n = lwip_recvfrom(fd_, m, sizeof(m), MSG_DONTWAIT, reinterpret_cast<struct sockaddr*>(&from), &fromLen);
    if (n <= 0) return;
    const size_t len = static_cast<size_t>(n);
    if (len < kHeader) continue;
    const uint16_t flags = be16(m + 2);
    const bool isQuery = !(flags & 0x8000) && ((flags >> 11) & 0xF) == 0;
    if (!isQuery) continue;
    String name;
    size_t qEnd = 0;
    const bool oneQuestion = be16(m + 4) == 1 && be16(m + 6) == 0 && be16(m + 8) == 0;
    uint8_t out[512];
    size_t o = 0;
    uint16_t rcode = static_cast<uint16_t>(DNSReplyCode::FormError);
    uint16_t answers = 0;
    size_t qLen = 0;
    if (oneQuestion && questionName(m, len, name, qEnd) && qEnd + 4 <= len) {
      qLen = qEnd + 4 - kHeader;
      const uint16_t qType = be16(m + qEnd), qClass = be16(m + qEnd + 2);
      if (domainName_.isEmpty() || name == domainName_) {
        rcode = static_cast<uint16_t>(DNSReplyCode::NoError);
        answers = (qType == 1 && qClass == 1) ? 1 : 0;  // A / IN
      } else {
        rcode = static_cast<uint16_t>(errorReplyCode_);
      }
    }
    if (kHeader + qLen + 16 > sizeof(out)) continue;
    memcpy(out, m, 2);                                                       // ID
    put16(out + 2, static_cast<uint16_t>(0x8000 | 0x0400 | (flags & 0x0100) | (rcode & 0xF)));  // QR AA RD rcode
    put16(out + 4, qLen ? 1 : 0);
    put16(out + 6, answers);
    put16(out + 8, 0);
    put16(out + 10, 0);
    o = kHeader;
    if (qLen) {
      memcpy(out + o, m + kHeader, qLen);
      o += qLen;
    }
    if (answers) {
      put16(out + o, 0xC00C);  // the question's name
      put16(out + o + 2, 1);   // A
      put16(out + o + 4, 1);   // IN
      out[o + 6] = static_cast<uint8_t>(ttl_ >> 24);
      out[o + 7] = static_cast<uint8_t>(ttl_ >> 16);
      out[o + 8] = static_cast<uint8_t>(ttl_ >> 8);
      out[o + 9] = static_cast<uint8_t>(ttl_);
      put16(out + o + 10, 4);
      const uint32_t ip = static_cast<uint32_t>(resolvedIP_);  // network order in memory
      memcpy(out + o + 12, &ip, 4);
      o += 16;
    }
    lwip_sendto(fd_, out, o, 0, reinterpret_cast<struct sockaddr*>(&from), fromLen);
  }
}
