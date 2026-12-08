// bobo-sifli SF-NET (step 8): arduino-esp32's WiFiClient (shim/m6/WiFiClient.h) on an lwIP TCP socket.
// connect(): DNS (lwIP, IPv4), non-blocking connect + select() bounded by setConnectionTimeout(); reads never
// block (available() = FIONREAD), writes block until sent or the socket fails (send timeout = getTimeout()).
#include <WiFiClient.h>

#include "lwip_sockets.h"

#include <cerrno>
#include <cstring>

#include <rtthread.h>

namespace {
bool resolve(const char* host, uint32_t& addr) {
  IPAddress ip;
  if (ip.fromString(host)) {
    addr = static_cast<uint32_t>(ip);
    return true;
  }
  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  struct addrinfo* res = nullptr;
  if (lwip_getaddrinfo(host, nullptr, &hints, &res) != 0 || !res) return false;
  addr = reinterpret_cast<const struct sockaddr_in*>(res->ai_addr)->sin_addr.s_addr;
  lwip_freeaddrinfo(res);
  return true;
}
}  // namespace

WiFiClient::~WiFiClient() { stop(); }

int WiFiClient::connect(IPAddress ip, uint16_t port) { return connect(ip, port, static_cast<int32_t>(connectTimeoutMs_)); }

int WiFiClient::connect(const char* host, uint16_t port) {
  return connect(host, port, static_cast<int32_t>(connectTimeoutMs_));
}

int WiFiClient::connect(const char* host, uint16_t port, int32_t timeoutMs) {
  uint32_t addr = 0;
  if (!host || !resolve(host, addr)) return 0;
  return connect(IPAddress(addr), port, timeoutMs);
}

int WiFiClient::connect(IPAddress ip, uint16_t port, int32_t timeoutMs) {
  stop();
  const int fd = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (fd < 0) return 0;
  int nb = 1;  // FIONBIO, not fcntl: newlib's O_NONBLOCK differs from lwIP's
  lwip_ioctl(fd, FIONBIO, &nb);
  struct sockaddr_in sa;
  memset(&sa, 0, sizeof(sa));
  sa.sin_family = AF_INET;
  sa.sin_port = lwip_htons(port);
  sa.sin_addr.s_addr = static_cast<uint32_t>(ip);
  int r = lwip_connect(fd, reinterpret_cast<struct sockaddr*>(&sa), sizeof(sa));
  if (r < 0 && errno != EINPROGRESS) {
    lwip_close(fd);
    return 0;
  }
  if (r < 0) {
    fd_set wfds;
    FD_ZERO(&wfds);
    FD_SET(fd, &wfds);
    struct timeval tv;
    const int32_t ms = timeoutMs > 0 ? timeoutMs : 3000;
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    r = lwip_select(fd + 1, nullptr, &wfds, nullptr, &tv);
    int err = 0;
    socklen_t len = sizeof(err);
    if (r <= 0 || lwip_getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) < 0 || err != 0) {
      lwip_close(fd);
      return 0;
    }
  }
  // Blocking from here; sends bounded by the stream timeout, reads polled (MSG_DONTWAIT).
  nb = 0;
  lwip_ioctl(fd, FIONBIO, &nb);
  struct timeval st;
  const unsigned long t = getTimeout() ? getTimeout() : 5000;
  st.tv_sec = static_cast<long>(t / 1000);
  st.tv_usec = static_cast<long>((t % 1000) * 1000);
  lwip_setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &st, sizeof(st));
  int one = 1;
  lwip_setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  fd_ = fd;
  peeked_ = -1;
  eof_ = false;
  return 1;
}

size_t WiFiClient::write(const uint8_t* buf, size_t size) {
  if (fd_ < 0 || !buf) return 0;
  size_t done = 0;
  while (done < size) {
    const int n = lwip_send(fd_, buf + done, size - done, 0);
    if (n > 0) {
      done += static_cast<size_t>(n);
      continue;
    }
    if (n < 0 && (errno == EINTR)) continue;
    eof_ = true;
    break;
  }
  return done;
}

int WiFiClient::available() {
  if (fd_ < 0) return 0;
  int n = 0;
  if (lwip_ioctl(fd_, FIONREAD, &n) < 0) n = 0;
  return n + (peeked_ >= 0 ? 1 : 0);
}

int WiFiClient::read() {
  uint8_t b;
  return read(&b, 1) == 1 ? b : -1;
}

int WiFiClient::read(uint8_t* buf, size_t size) {
  if (fd_ < 0 || !buf || !size) return -1;
  size_t off = 0;
  if (peeked_ >= 0) {
    buf[off++] = static_cast<uint8_t>(peeked_);
    peeked_ = -1;
    if (off == size) return 1;
  }
  const int n = lwip_recv(fd_, buf + off, size - off, MSG_DONTWAIT);
  if (n > 0) return static_cast<int>(off) + n;
  if (n == 0) eof_ = true;
  else if (errno != EAGAIN && errno != EWOULDBLOCK) eof_ = true;
  return off ? static_cast<int>(off) : -1;
}

int WiFiClient::peek() {
  if (peeked_ >= 0) return peeked_;
  uint8_t b;
  if (fd_ < 0) return -1;
  const int n = lwip_recv(fd_, &b, 1, MSG_DONTWAIT);
  if (n == 1) {
    peeked_ = b;
    return b;
  }
  if (n == 0) eof_ = true;
  return -1;
}

void WiFiClient::stop() {
  if (fd_ >= 0) {
    lwip_shutdown(fd_, SHUT_RDWR);
    lwip_close(fd_);
  }
  fd_ = -1;
  peeked_ = -1;
  eof_ = false;
}

uint8_t WiFiClient::connected() {
  if (fd_ < 0) return 0;
  if (available() > 0) return 1;  // data still buffered after the peer closed counts: callers drain it
  if (eof_) return 0;
  uint8_t b;
  const int r = lwip_recv(fd_, &b, 1, MSG_PEEK | MSG_DONTWAIT);
  if (r == 0) {
    eof_ = true;
    return 0;
  }
  if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
    eof_ = true;
    return 0;
  }
  return 1;
}

int WiFiClient::setNoDelay(bool on) {
  if (fd_ < 0) return -1;
  int v = on ? 1 : 0;
  return lwip_setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY, &v, sizeof(v));
}

IPAddress WiFiClient::remoteIP() const {
  if (fd_ < 0) return IPAddress();
  struct sockaddr_in sa;
  socklen_t len = sizeof(sa);
  if (lwip_getpeername(fd_, reinterpret_cast<struct sockaddr*>(&sa), &len) < 0) return IPAddress();
  return IPAddress(static_cast<uint32_t>(sa.sin_addr.s_addr));
}

uint16_t WiFiClient::remotePort() const {
  if (fd_ < 0) return 0;
  struct sockaddr_in sa;
  socklen_t len = sizeof(sa);
  if (lwip_getpeername(fd_, reinterpret_cast<struct sockaddr*>(&sa), &len) < 0) return 0;
  return lwip_ntohs(sa.sin_port);
}
