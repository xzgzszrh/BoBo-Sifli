// bobo-sifli SF-GAPS: arduino-esp32 4.0's NetworkClient / NetworkServer (shim/gaps/NetworkClient.h, NetworkServer.h)
// on lwIP 2.1.2 sockets - what the LAN file-transfer server (arduino-esp32 WebServer + links2004 WebSocketsServer,
// compiled unchanged) runs on. Everything runs on BoBo's UI loop (CrossPointWebServerActivity::loop ->
// handleClient), like on ESP32: no task of its own.
#include <NetworkClient.h>
#include <NetworkServer.h>

#include <bobo/os.h>
#include <rtthread.h>

#include <cerrno>
#include <cstring>

#include "../net/lwip_sockets.h"

namespace gaps::netstat {
// Console counters (app/gaps/gaps_cmds_sifli.cpp: bobo_gaps net).
uint32_t accepted = 0;
uint32_t listenFailed = 0;
uint64_t bytesIn = 0;
uint64_t bytesOut = 0;
uint32_t sendTimeouts = 0;
}  // namespace gaps::netstat

namespace {
constexpr unsigned long kDefaultSendTimeoutMs = 5000;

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

void setSendTimeout(int fd, unsigned long ms) {
  struct timeval tv;
  tv.tv_sec = static_cast<long>(ms / 1000);
  tv.tv_usec = static_cast<long>((ms % 1000) * 1000);
  lwip_setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}
}  // namespace

struct NetworkClient::Handle {
  explicit Handle(int f) : fd(f) {}
  ~Handle() { close(); }
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
  void close() {
    if (fd >= 0) {
      lwip_shutdown(fd, SHUT_RDWR);
      lwip_close(fd);
    }
    fd = -1;
    peeked = -1;
    eof = false;
  }
  int fd;
  int peeked = -1;
  bool eof = false;
  unsigned long sendTimeoutMs = 0;  // what SO_SNDTIMEO is set to
};

NetworkClient::NetworkClient() = default;
NetworkClient::NetworkClient(int fd) {
  if (fd >= 0) h_ = std::make_shared<Handle>(fd);
}
NetworkClient::~NetworkClient() = default;

int NetworkClient::fd() const { return h_ ? h_->fd : -1; }

int NetworkClient::connect(IPAddress ip, uint16_t port) {
  return connect(ip, port, static_cast<int32_t>(connectTimeoutMs_));
}

int NetworkClient::connect(const char* host, uint16_t port) {
  return connect(host, port, static_cast<int32_t>(connectTimeoutMs_));
}

int NetworkClient::connect(const char* host, uint16_t port, int32_t timeoutMs) {
  uint32_t addr = 0;
  if (!host || !resolve(host, addr)) return 0;
  return connect(IPAddress(addr), port, timeoutMs);
}

int NetworkClient::connect(IPAddress ip, uint16_t port, int32_t timeoutMs) {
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
  nb = 0;
  lwip_ioctl(fd, FIONBIO, &nb);
  h_ = std::make_shared<Handle>(fd);
  return 1;
}

size_t NetworkClient::write(const uint8_t* buf, size_t size) {
  if (!h_ || h_->fd < 0 || !buf || !size) return 0;
  const unsigned long t = getTimeout() ? getTimeout() : kDefaultSendTimeoutMs;
  if (h_->sendTimeoutMs != t) {
    setSendTimeout(h_->fd, t);
    h_->sendTimeoutMs = t;
  }
  size_t done = 0;
  while (done < size) {
    const int n = lwip_send(h_->fd, buf + done, size - done, 0);
    if (n > 0) {
      done += static_cast<size_t>(n);
      continue;
    }
    if (n < 0 && errno == EINTR) continue;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      ++gaps::netstat::sendTimeouts;  // SO_SNDTIMEO: no progress for getTimeout() ms
    } else {
      h_->eof = true;
    }
    break;
  }
  gaps::netstat::bytesOut += done;
  return done;
}

size_t NetworkClient::write(Stream& stream) { return write(stream, 0); }

size_t NetworkClient::write(Stream& stream, size_t length) {
  // arduino-esp32: copy the stream in HTTP_DOWNLOAD_UNIT_SIZE pieces; length 0 = until the stream ends.
  uint8_t chunk[1436];
  size_t total = 0;
  while (!length || total < length) {
    size_t want = sizeof(chunk);
    if (length && length - total < want) want = length - total;
    const int avail = stream.available();
    if (avail <= 0) break;
    if (static_cast<size_t>(avail) < want) want = static_cast<size_t>(avail);
    const size_t got = stream.readBytes(reinterpret_cast<char*>(chunk), want);
    if (!got) break;
    const size_t sent = write(chunk, got);
    total += sent;
    if (sent != got) break;
  }
  return total;
}

int NetworkClient::available() {
  if (!h_ || h_->fd < 0) return 0;
  int n = 0;
  if (lwip_ioctl(h_->fd, FIONREAD, &n) < 0) n = 0;
  return n + (h_->peeked >= 0 ? 1 : 0);
}

int NetworkClient::read() {
  uint8_t b;
  return read(&b, 1) == 1 ? b : -1;
}

int NetworkClient::read(uint8_t* buf, size_t size) {
  if (!h_ || h_->fd < 0 || !buf || !size) return -1;
  size_t off = 0;
  if (h_->peeked >= 0) {
    buf[off++] = static_cast<uint8_t>(h_->peeked);
    h_->peeked = -1;
    if (off == size) {
      gaps::netstat::bytesIn += 1;
      return 1;
    }
  }
  const int n = lwip_recv(h_->fd, buf + off, size - off, MSG_DONTWAIT);
  if (n > 0) {
    gaps::netstat::bytesIn += static_cast<uint64_t>(n) + off;
    return static_cast<int>(off) + n;
  }
  if (n == 0)
    h_->eof = true;
  else if (errno != EAGAIN && errno != EWOULDBLOCK)
    h_->eof = true;
  if (off) gaps::netstat::bytesIn += off;
  return off ? static_cast<int>(off) : -1;
}

int NetworkClient::timedRead() {
  const uint32_t start = bobo::os::now_ms();
  for (;;) {
    const int c = read();
    if (c >= 0) return c;
    if (!h_ || h_->fd < 0 || h_->eof) return -1;
    if (bobo::os::now_ms() - start >= getTimeout()) return -1;
    bobo::os::sleep_ms(1);
  }
}

size_t NetworkClient::readBytes(char* buf, size_t n) {
  size_t got = 0;
  uint32_t last = bobo::os::now_ms();
  while (got < n) {
    const int r = read(reinterpret_cast<uint8_t*>(buf) + got, n - got);
    if (r > 0) {
      got += static_cast<size_t>(r);
      last = bobo::os::now_ms();
      continue;
    }
    if (!h_ || h_->fd < 0 || h_->eof) break;
    if (bobo::os::now_ms() - last >= getTimeout()) break;
    bobo::os::sleep_ms(1);
  }
  return got;
}

String NetworkClient::readStringUntil(char terminator) {
  String s;
  int c;
  while ((c = timedRead()) >= 0 && c != terminator) s += static_cast<char>(c);
  return s;
}

int NetworkClient::peek() {
  if (!h_ || h_->fd < 0) return -1;
  if (h_->peeked >= 0) return h_->peeked;
  uint8_t b;
  const int n = lwip_recv(h_->fd, &b, 1, MSG_DONTWAIT);
  if (n == 1) {
    h_->peeked = b;
    return b;
  }
  if (n == 0) h_->eof = true;
  return -1;
}

void NetworkClient::clear() {
  uint8_t sink[128];
  while (available() > 0 && read(sink, sizeof(sink)) > 0) {
  }
}

void NetworkClient::stop() {
  if (h_) h_->close();
  h_.reset();
}

uint8_t NetworkClient::connected() {
  if (!h_ || h_->fd < 0) return 0;
  if (available() > 0) return 1;  // data still buffered after the peer closed counts: callers drain it
  if (h_->eof) return 0;
  uint8_t b;
  const int r = lwip_recv(h_->fd, &b, 1, MSG_PEEK | MSG_DONTWAIT);
  if (r == 0) {
    h_->eof = true;
    return 0;
  }
  if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
    h_->eof = true;
    return 0;
  }
  return 1;
}

int NetworkClient::setNoDelay(bool on) {
  if (!h_ || h_->fd < 0) return -1;
  int v = on ? 1 : 0;
  return lwip_setsockopt(h_->fd, IPPROTO_TCP, TCP_NODELAY, &v, sizeof(v));
}

IPAddress NetworkClient::remoteIP() const {
  if (!h_ || h_->fd < 0) return IPAddress();
  struct sockaddr_in sa;
  socklen_t len = sizeof(sa);
  if (lwip_getpeername(h_->fd, reinterpret_cast<struct sockaddr*>(&sa), &len) < 0) return IPAddress();
  return IPAddress(static_cast<uint32_t>(sa.sin_addr.s_addr));
}

uint16_t NetworkClient::remotePort() const {
  if (!h_ || h_->fd < 0) return 0;
  struct sockaddr_in sa;
  socklen_t len = sizeof(sa);
  if (lwip_getpeername(h_->fd, reinterpret_cast<struct sockaddr*>(&sa), &len) < 0) return 0;
  return lwip_ntohs(sa.sin_port);
}

IPAddress NetworkClient::localIP() const {
  if (!h_ || h_->fd < 0) return IPAddress();
  struct sockaddr_in sa;
  socklen_t len = sizeof(sa);
  if (lwip_getsockname(h_->fd, reinterpret_cast<struct sockaddr*>(&sa), &len) < 0) return IPAddress();
  return IPAddress(static_cast<uint32_t>(sa.sin_addr.s_addr));
}

uint16_t NetworkClient::localPort() const {
  if (!h_ || h_->fd < 0) return 0;
  struct sockaddr_in sa;
  socklen_t len = sizeof(sa);
  if (lwip_getsockname(h_->fd, reinterpret_cast<struct sockaddr*>(&sa), &len) < 0) return 0;
  return lwip_ntohs(sa.sin_port);
}

// ---------------------------------------------------------------------------------------------------------------

void NetworkServer::begin(uint16_t port) { begin(port, 1); }

void NetworkServer::begin(uint16_t port, int reuseEnable) {
  if (listening_) return;
  if (port) port_ = port;
  fd_ = lwip_socket(AF_INET, SOCK_STREAM, 0);
  if (fd_ < 0) {
    ++gaps::netstat::listenFailed;
    rt_kprintf("BOBO_GAPS net listen %u: socket failed (%d)\n", static_cast<unsigned>(port_), errno);
    return;
  }
  if (reuseEnable) {
    int one = 1;
    lwip_setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));  // ignored if lwIP lacks SO_REUSE
  }
  struct sockaddr_in sa;
  memset(&sa, 0, sizeof(sa));
  sa.sin_family = AF_INET;
  sa.sin_port = lwip_htons(port_);
  sa.sin_addr.s_addr = static_cast<uint32_t>(addr_);  // 0.0.0.0 = every interface
  if (lwip_bind(fd_, reinterpret_cast<struct sockaddr*>(&sa), sizeof(sa)) < 0 || lwip_listen(fd_, maxClients_) < 0) {
    ++gaps::netstat::listenFailed;
    rt_kprintf("BOBO_GAPS net listen %u: bind/listen failed (%d)\n", static_cast<unsigned>(port_), errno);
    lwip_close(fd_);
    fd_ = -1;
    return;
  }
  int nb = 1;
  lwip_ioctl(fd_, FIONBIO, &nb);
  listening_ = true;
}

int NetworkServer::setTimeout(uint32_t seconds) {
  acceptTimeoutS_ = seconds;
  return 0;
}

bool NetworkServer::hasClient() {
  if (!listening_) return false;
  if (acceptedFd_ >= 0) return true;
  acceptedFd_ = lwip_accept(fd_, nullptr, nullptr);
  return acceptedFd_ >= 0;
}

NetworkClient NetworkServer::accept() {
  if (!listening_) return NetworkClient();
  int c = acceptedFd_;
  acceptedFd_ = -1;
  if (c < 0) c = lwip_accept(fd_, nullptr, nullptr);
  if (c < 0) return NetworkClient();
  int nb = 0;  // the connection itself: blocking sends (SO_SNDTIMEO), reads polled with MSG_DONTWAIT
  lwip_ioctl(c, FIONBIO, &nb);
  if (noDelay_) {
    int one = 1;
    lwip_setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  }
  ++gaps::netstat::accepted;
  return NetworkClient(c);
}

void NetworkServer::end() {
  if (acceptedFd_ >= 0) {
    lwip_close(acceptedFd_);
    acceptedFd_ = -1;
  }
  if (fd_ >= 0) {
    lwip_close(fd_);
    fd_ = -1;
  }
  listening_ = false;
}
