// bobo-sifli SF-GAPS: localmdns:: (src/network/LocalMdns.h) on SiFli. ESP32 runs ESP-IDF's mdns component (its own
// task) with the hostname "bobo" while 传输 is open, so the page's "http://bobo.local/" works. SiFli's lwIP build has
// no mDNS responder (LWIP_MDNS_RESPONDER off), so this is a minimal one for exactly that (RFC 6762): one A record,
// bobo.local -> the station address, on 224.0.0.251:5353 (IGMP is on: RT_LWIP_IGMP), in a small thread of its own
// while the lease is held - announce twice at start, answer A/ANY queries (multicast; unicast to the asker for QU
// questions and legacy one-shot queries from ports other than 5353, which also get the question echoed and TTL 10),
// a goodbye (TTL 0) at release. No probing/conflict resolution, no service records (ESP32's BoBo adds none either).
// The cloud-app OAuth callback's mDNS probe (acquireAuth/checkAuth, AppAuthInbox) is SF-INT's cloud-app work and
// is not compiled on SiFli; those two report a network error.
#include "network/LocalMdns.h"

#include <WiFi.h>
#include <rtthread.h>

#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstring>

#include "../net/lwip_sockets.h"

namespace gaps::mdnsstat {
uint32_t queries = 0;
uint32_t answers = 0;
uint32_t announces = 0;
}  // namespace gaps::mdnsstat

namespace {
constexpr uint16_t kPort = 5353;
constexpr uint32_t kTtl = 120;
constexpr const char* kName = "bobo.local";

const void* g_owner = nullptr;
std::atomic<bool> g_stop{false};
rt_sem_t g_exited = nullptr;
int g_fd = -1;
uint32_t g_ip = 0;  // network order

uint16_t be16(const uint8_t* p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }
void put16(uint8_t* p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v >> 8);
  p[1] = static_cast<uint8_t>(v);
}

size_t putName(uint8_t* p) {  // \4bobo\5local\0
  static const uint8_t kWire[] = {4, 'b', 'o', 'b', 'o', 5, 'l', 'o', 'c', 'a', 'l', 0};
  memcpy(p, kWire, sizeof(kWire));
  return sizeof(kWire);
}

// The name at m[o] (labels, compression allowed) in lowercase dotted form; o moves past it in the message.
bool readName(const uint8_t* m, size_t len, size_t& o, char* out, size_t outLen) {
  size_t pos = o, n = 0;
  bool jumped = false;
  for (int hops = 0; hops < 16 && pos < len; ++hops) {
    const uint8_t l = m[pos];
    if (l == 0) {
      if (!jumped) o = pos + 1;
      out[n] = 0;
      return true;
    }
    if ((l & 0xC0) == 0xC0) {
      if (pos + 1 >= len) return false;
      if (!jumped) o = pos + 2;
      jumped = true;
      pos = static_cast<size_t>(((l & 0x3F) << 8) | m[pos + 1]);
      continue;
    }
    if (l & 0xC0 || pos + 1 + l > len) return false;
    if (n && n + 1 < outLen) out[n++] = '.';
    for (uint8_t i = 0; i < l && n + 1 < outLen; ++i) out[n++] = static_cast<char>(tolower(m[pos + 1 + i]));
    pos += 1 + l;
  }
  return false;
}

void sendTo(const uint8_t* buf, size_t n, uint32_t addr, uint16_t port) {
  struct sockaddr_in to;
  memset(&to, 0, sizeof(to));
  to.sin_family = AF_INET;
  to.sin_port = lwip_htons(port);
  to.sin_addr.s_addr = addr;
  lwip_sendto(g_fd, buf, n, 0, reinterpret_cast<struct sockaddr*>(&to), sizeof(to));
}

uint32_t groupAddr() { return static_cast<uint32_t>(IPAddress(224, 0, 0, 251)); }

// A response with our A record. legacyId >= 0: a legacy unicast answer (same ID, the question echoed, TTL <= 10).
size_t response(uint8_t* out, uint32_t ttl, int legacyId) {
  size_t o = 0;
  put16(out, legacyId >= 0 ? static_cast<uint16_t>(legacyId) : 0);
  put16(out + 2, 0x8400);  // response, authoritative
  put16(out + 4, legacyId >= 0 ? 1 : 0);
  put16(out + 6, 1);
  put16(out + 8, 0);
  put16(out + 10, 0);
  o = 12;
  if (legacyId >= 0) {
    o += putName(out + o);
    put16(out + o, 1);      // A
    put16(out + o + 2, 1);  // IN
    o += 4;
  }
  o += putName(out + o);
  put16(out + o, 1);                                         // A
  put16(out + o + 2, legacyId >= 0 ? 0x0001 : 0x8001);       // IN (+ cache flush on multicast)
  out[o + 4] = static_cast<uint8_t>(ttl >> 24);
  out[o + 5] = static_cast<uint8_t>(ttl >> 16);
  out[o + 6] = static_cast<uint8_t>(ttl >> 8);
  out[o + 7] = static_cast<uint8_t>(ttl);
  put16(out + o + 8, 4);
  memcpy(out + o + 10, &g_ip, 4);
  return o + 14;
}

void announce(uint32_t ttl) {
  uint8_t out[64];
  sendTo(out, response(out, ttl, -1), groupAddr(), kPort);
  ++gaps::mdnsstat::announces;
}

void handle(const uint8_t* m, size_t len, uint32_t fromAddr, uint16_t fromPort) {
  if (len < 12) return;
  const uint16_t flags = be16(m + 2);
  if (flags & 0x8000 || ((flags >> 11) & 0xF) != 0) return;  // responses / non-standard queries
  ++gaps::mdnsstat::queries;
  const unsigned qd = be16(m + 4);
  size_t o = 12;
  bool wantMulticast = false, wantUnicast = false;
  for (unsigned i = 0; i < qd && i < 16; ++i) {
    char name[256];
    if (!readName(m, len, o, name, sizeof(name)) || o + 4 > len) return;
    const uint16_t type = be16(m + o), cls = be16(m + o + 2);
    o += 4;
    if (strcmp(name, kName) != 0 || (type != 1 && type != 255) || (cls & 0x7FFF) != 1) continue;
    if (fromPort != kPort || (cls & 0x8000))
      wantUnicast = true;
    else
      wantMulticast = true;
  }
  uint8_t out[64];
  if (wantUnicast) {
    const bool legacy = fromPort != kPort;
    sendTo(out, response(out, legacy ? 10 : kTtl, legacy ? be16(m) : -1), fromAddr, fromPort);
    ++gaps::mdnsstat::answers;
  }
  if (wantMulticast) {
    sendTo(out, response(out, kTtl, -1), groupAddr(), kPort);
    ++gaps::mdnsstat::answers;
  }
}

void responderMain(void*) {
  uint8_t buf[512];
  announce(kTtl);
  rt_tick_t second = rt_tick_get() + rt_tick_from_millisecond(1000);
  bool announcedTwice = false;
  while (!g_stop.load()) {
    struct sockaddr_in from;
    socklen_t fromLen = sizeof(from);
    const int n = lwip_recvfrom(g_fd, buf, sizeof(buf), 0, reinterpret_cast<struct sockaddr*>(&from), &fromLen);
    if (n > 0) handle(buf, static_cast<size_t>(n), from.sin_addr.s_addr, lwip_ntohs(from.sin_port));
    if (!announcedTwice && static_cast<int32_t>(rt_tick_get() - second) >= 0) {
      announce(kTtl);
      announcedTwice = true;
    }
  }
  announce(0);  // goodbye
  lwip_close(g_fd);
  g_fd = -1;
  rt_sem_release(g_exited);
}
}  // namespace

namespace localmdns {

bool acquireBobo(const void* owner) {
  if (g_owner) return g_owner == owner;
  const IPAddress ip = WiFi.localIP();
  g_ip = static_cast<uint32_t>(ip);
  if (!g_ip) return false;
  const int fd = lwip_socket(AF_INET, SOCK_DGRAM, 0);
  if (fd < 0) return false;
  int one = 1;
  lwip_setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  struct sockaddr_in sa;
  memset(&sa, 0, sizeof(sa));
  sa.sin_family = AF_INET;
  sa.sin_port = lwip_htons(kPort);
  struct ip_mreq mreq;
  mreq.imr_multiaddr.s_addr = groupAddr();
  mreq.imr_interface.s_addr = g_ip;
  unsigned char ttl = 255;
  struct timeval tv = {0, 250 * 1000};  // the thread checks the stop flag 4x per second
  if (lwip_bind(fd, reinterpret_cast<struct sockaddr*>(&sa), sizeof(sa)) < 0 ||
      lwip_setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) < 0) {
    rt_kprintf("BOBO_GAPS mdns: bind/join failed (%d)\n", errno);
    lwip_close(fd);
    return false;
  }
  lwip_setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
  lwip_setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  if (!g_exited) g_exited = rt_sem_create("mdnsx", 0, RT_IPC_FLAG_FIFO);
  g_fd = fd;
  g_stop.store(false);
  rt_thread_t th = g_exited ? rt_thread_create("bobo_mdns", responderMain, nullptr, 2048, 24, 10) : nullptr;
  if (!th) {
    lwip_close(fd);
    g_fd = -1;
    return false;
  }
  g_owner = owner;
  rt_thread_startup(th);
  rt_kprintf("BOBO_GAPS mdns: bobo.local -> %s\n", ip.toString().c_str());
  return true;
}

int acquireAuth(const void*) { return -1; }

int checkAuth(const void*) { return -1; }

void release(const void* owner) {
  if (!owner || owner != g_owner) return;
  g_stop.store(true);
  if (rt_sem_take(g_exited, rt_tick_from_millisecond(2000)) != RT_EOK)
    rt_kprintf("BOBO_GAPS mdns: responder did not stop in 2 s\n");
  g_owner = nullptr;
}

}  // namespace localmdns
