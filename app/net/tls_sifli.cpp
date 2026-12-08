// bobo-sifli SF-NET (step 8): freeink::SecureClient (SecureNet's SecureClient.h, unchanged) on mbedTLS 2.28 +
// an lwIP socket - the TLS under SecureHttpClient / fetchResumable / HttpDownloader on SiFli (bobo::net::TlsClient).
// Behaviour = the ESP32 backends' (STEP8-NET section 3):
//   1  the chain is verified AND the host name (mbedtls_ssl_set_hostname: SNI + CN/SAN check); default trust = the
//      ESP-IDF certificate bundle (Mozilla roots, third_party/esp-crt-bundle, the very file the S31 embeds), looked
//      up per chain like esp_crt_bundle.c; setCACert(roots) trusts exactly those roots and a root that does not
//      parse FAILS the connection (never a fallback to the bundle);
//   5  validity dates count once the clock is set (> 2025-01-01, SNTP), as on ESP32/wolfSSL;
//   6  there is no insecure mode: setInsecure() verifies against the bundle, as the ESP32 mbedTLS backend;
//  10  TLS memory in PSRAM (mbedtls_platform_set_calloc_free; ESP32: TlsMemory.cpp spills >= 1 KiB to PSRAM).
// Reads are non-blocking (0 when nothing is decrypted or queued), like the ESP32 mbedTLS backend.
// Logs carry no host name (https:: callers log no URL component; stricter than the ESP32 SecureClient).
#include <SecureClient.h>

#include <Logging.h>

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/md.h>
#include <mbedtls/net_sockets.h>  // MBEDTLS_ERR_NET_* (net_sockets.c itself is not built: the BIO is ours)
#include <mbedtls/pk.h>
#include <mbedtls/platform.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

#include "lwip_sockets.h"

#include <rtthread.h>

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "epd_memory.h"

extern "C" const uint8_t bobo_x509_crt_bundle[];
extern "C" const uint8_t bobo_x509_crt_bundle_end[];
// The bundle, linked in (.incbin of third_party/esp-crt-bundle/x509_crt_bundle).
__asm__(
    "  .section .rodata.bobo_x509_crt_bundle,\"a\"\n"
    "  .balign 4\n"
    "  .global bobo_x509_crt_bundle\n"
    "bobo_x509_crt_bundle:\n"
    "  .incbin \"x509_crt_bundle\"\n"
    "  .global bobo_x509_crt_bundle_end\n"
    "bobo_x509_crt_bundle_end:\n"
    "  .byte 0\n"
    "  .text\n");

namespace {

// bobo_tlsstall <n> (2.5.5, the font-list hang test): the next n TLS connections take the TCP connection and then
// never get a handshake, like a server that accepts and never answers (connectWithMethod). 0 = off (the default).
std::atomic<int> g_testStall{0};
bool testStallTake() {
  int n = g_testStall.load();
  while (n > 0 && !g_testStall.compare_exchange_weak(n, n - 1)) {
  }
  return n > 0;
}

// ---- TLS memory: PSRAM (SiFli-EPD-Platform src/services/net/tls_memory.c does the same) ----
std::atomic<size_t> g_tlsLive{0}, g_tlsPeak{0};
struct AllocHdr {
  size_t size;
  size_t pad;
};
void* tlsCalloc(size_t n, size_t size) {
  if (!n || !size || n > (64u * 1024 * 1024) / size) return nullptr;
  const size_t bytes = n * size;
  auto* h = static_cast<AllocHdr*>(epd_app_alloc(bytes + sizeof(AllocHdr), EPD_APP_PSRAM));
  if (!h) return nullptr;
  memset(h + 1, 0, bytes);
  h->size = bytes;
  const size_t live = g_tlsLive.fetch_add(bytes) + bytes;
  size_t peak = g_tlsPeak.load();
  while (live > peak && !g_tlsPeak.compare_exchange_weak(peak, live)) {
  }
  return h + 1;
}
void tlsFree(void* p) {
  if (!p) return;
  auto* h = static_cast<AllocHdr*>(p) - 1;
  g_tlsLive.fetch_sub(h->size);
  epd_app_free(h);
}

// ---- the certificate bundle (ESP-IDF format, see third_party/esp-crt-bundle/NOTICE.md) ----
uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24); }

bool bundleOk() {
  const size_t size = static_cast<size_t>(bobo_x509_crt_bundle_end - bobo_x509_crt_bundle);
  if (size < 8) return false;
  const uint32_t first = le32(bobo_x509_crt_bundle);
  if (first < 4 || first % 4 || first >= size) return false;
  const uint32_t count = first / 4;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t off = le32(bobo_x509_crt_bundle + 4 * i);
    if (off + 4 > size) return false;
    const uint8_t* c = bobo_x509_crt_bundle + off;
    if (off + 4u + le16(c) + le16(c + 2) > size) return false;
  }
  return true;
}

uint32_t bundleCount() { return le32(bobo_x509_crt_bundle) / 4; }

const uint8_t* bundleFind(const unsigned char* issuer, size_t issuerLen) {
  if (!issuer || !issuerLen) return nullptr;
  int lo = 0, hi = static_cast<int>(bundleCount()) - 1;
  while (lo <= hi) {
    const int mid = (lo + hi) / 2;
    const uint8_t* c = bobo_x509_crt_bundle + le32(bobo_x509_crt_bundle + 4 * mid);
    const uint16_t nameLen = le16(c);
    const int cmp = memcmp(issuer, c + 4, issuerLen < nameLen ? issuerLen : nameLen);
    if (cmp == 0) return c;
    if (cmp < 0)
      hi = mid - 1;
    else
      lo = mid + 1;
  }
  return nullptr;
}

// The child's signature against a bundle root's public key (mbedTLS 2.28 version of esp_crt_check_signature).
int checkSignature(const mbedtls_x509_crt* child, const uint8_t* key, size_t keyLen) {
  mbedtls_pk_context pk;
  mbedtls_pk_init(&pk);
  int ret = mbedtls_pk_parse_public_key(&pk, key, keyLen);
  if (ret == 0) {
    const mbedtls_md_info_t* md = mbedtls_md_info_from_type(child->sig_md);
    unsigned char hash[MBEDTLS_MD_MAX_SIZE];
    if (!md) {
      ret = MBEDTLS_ERR_X509_FEATURE_UNAVAILABLE;
    } else if ((ret = mbedtls_md(md, child->tbs.p, child->tbs.len, hash)) == 0) {
      ret = mbedtls_pk_verify_ext(child->sig_pk, child->sig_opts, &pk, child->sig_md, hash, mbedtls_md_get_size(md),
                                  child->sig.p, child->sig.len);
    }
  }
  mbedtls_pk_free(&pk);
  return ret;
}

// Clock set by SNTP (after 2025-01-01): certificate dates count from then on.
constexpr time_t kClockSet = 1735689600;

// verify callback, every certificate of the chain (top first). bundle: no CA chain of our own, so the top reports
// NOT_TRUSTED here and is checked against the bundle root named by its issuer.
int verifyCb(void* bundle, mbedtls_x509_crt* crt, int, uint32_t* flags) {
  if (time(nullptr) < kClockSet) *flags &= ~(MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE);
  if (!bundle) return 0;
  // A trusted bundle root may sign with a weak hash (esp_crt_verify_callback does the same).
  const uint32_t filtered = *flags & ~MBEDTLS_X509_BADCERT_BAD_MD;
  if (filtered != MBEDTLS_X509_BADCERT_NOT_TRUSTED) return 0;
  const uint8_t* root = bundleFind(crt->issuer_raw.p, crt->issuer_raw.len);
  if (!root) {
    LOG_ERR("TLS", "no trusted root in the bundle for this chain");
    return MBEDTLS_ERR_X509_CERT_VERIFY_FAILED;
  }
  const int ret = checkSignature(crt, root + 4 + le16(root), le16(root + 2));
  if (ret != 0) {
    LOG_ERR("TLS", "bundle root matched, signature check failed: -0x%x", static_cast<unsigned>(-ret));
    return MBEDTLS_ERR_X509_CERT_VERIFY_FAILED;
  }
  *flags = 0;
  return 0;
}

// An empty certificate as the CA chain when the bundle decides (ESP-IDF's s_dummy_crt): with VERIFY_REQUIRED
// mbedTLS needs a chain; this one matches nothing, so the top of every peer chain reaches verifyCb.
mbedtls_x509_crt g_placeholder;

struct Session {
  mbedtls_ssl_context ssl;
  mbedtls_ssl_config conf;
  mbedtls_x509_crt roots;
  mbedtls_ctr_drbg_context drbg;
  mbedtls_entropy_context entropy;
  int fd;
};

int bioSend(void* ctx, const unsigned char* buf, size_t len) {
  const int fd = static_cast<Session*>(ctx)->fd;
  const int n = lwip_send(fd, buf, len, MSG_DONTWAIT);
  if (n >= 0) return n;
  if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_WRITE;
  return MBEDTLS_ERR_NET_SEND_FAILED;
}

int bioRecv(void* ctx, unsigned char* buf, size_t len) {
  const int fd = static_cast<Session*>(ctx)->fd;
  const int n = lwip_recv(fd, buf, len, MSG_DONTWAIT);
  if (n > 0) return n;
  if (n == 0) return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;  // the peer closed the TCP connection
  if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_READ;
  return MBEDTLS_ERR_NET_RECV_FAILED;
}

void waitIo(int fd, bool write, uint32_t ms) {
  fd_set set;
  FD_ZERO(&set);
  FD_SET(fd, &set);
  struct timeval tv;
  tv.tv_sec = 0;
  tv.tv_usec = static_cast<long>(ms) * 1000;
  lwip_select(fd + 1, write ? nullptr : &set, write ? &set : nullptr, nullptr, &tv);
}

Session* S(void* p) { return static_cast<Session*>(p); }

int socketPending(int fd) {
  int n = 0;
  if (fd < 0 || lwip_ioctl(fd, FIONREAD, &n) < 0) return 0;
  return n > 0 ? n : 0;
}

bool socketClosed(int fd) {
  if (fd < 0) return true;
  uint8_t b;
  const int r = lwip_recv(fd, &b, 1, MSG_PEEK | MSG_DONTWAIT);
  if (r == 0) return true;
  return r < 0 && errno != EAGAIN && errno != EWOULDBLOCK;
}

uint32_t nowMs() { return static_cast<uint32_t>(rt_tick_get_millisecond()); }

}  // namespace

extern "C" int bobo_tls_init(void) {
  mbedtls_platform_set_calloc_free(tlsCalloc, tlsFree);
  mbedtls_x509_crt_init(&g_placeholder);
  if (!bundleOk()) LOG_ERR("TLS", "certificate bundle malformed");
  return 0;
}
// Before any thread can open a connection (the platform installs its hooks at the same level).
INIT_COMPONENT_EXPORT(bobo_tls_init);

extern "C" void bobo_tls_report(void) {
  rt_kprintf("[TLS] bundle=%lu roots (%s) live=%lu peak=%lu B (PSRAM)\n", static_cast<unsigned long>(bundleCount()),
             bundleOk() ? "ok" : "BAD", static_cast<unsigned long>(g_tlsLive.load()),
             static_cast<unsigned long>(g_tlsPeak.load()));
}
// Offline check of the certificate decisions SecureClient makes (no network): the verification calls of a handshake
// (mbedtls_x509_crt_verify with this file's CA setup and verify callback) on local test certificates
// (tls_selftest_data.h) and on BoBo Cloud's pinned roots (src/diagnostics/SupportTrustRoots.h). Prints PASS/FAIL.
#include "diagnostics/SupportTrustRoots.h"
#include "tls_selftest_data.h"
extern "C" int bobo_tls_selftest(void) {
  int failed = 0;
  auto parse = [](mbedtls_x509_crt& c, const char* pem) {
    mbedtls_x509_crt_init(&c);
    return mbedtls_x509_crt_parse(&c, reinterpret_cast<const unsigned char*>(pem), strlen(pem) + 1);
  };
  auto check = [&failed](const char* name, bool ok, int ret, uint32_t flags) {
    rt_kprintf("[TLS] selftest %-44s %s (ret -0x%x flags 0x%lx)\n", name, ok ? "PASS" : "FAIL", static_cast<unsigned>(-ret),
               static_cast<unsigned long>(flags));
    if (!ok) ++failed;
  };
  mbedtls_x509_crt root, leaf, expired, pinned, isrg;
  const int pr = parse(root, kTestRootPem), pl = parse(leaf, kTestLeafPem), pe = parse(expired, kTestExpiredPem);
  check("parse test root/leaf/expired", pr == 0 && pl == 0 && pe == 0, pr | pl | pe, 0);
  uint32_t flags = 0;
  // 1: pinned root, right host name
  int ret = mbedtls_x509_crt_verify(&leaf, &root, nullptr, "bobo-tls-test.local", &flags, verifyCb, nullptr);
  check("pinned root, matching host -> accept", ret == 0 && flags == 0, ret, flags);
  // 2: pinned root, other host name (SNI is no authentication: the name is checked)
  flags = 0;
  ret = mbedtls_x509_crt_verify(&leaf, &root, nullptr, "mismatch.invalid", &flags, verifyCb, nullptr);
  check("pinned root, other host -> reject", ret != 0 && (flags & MBEDTLS_X509_BADCERT_CN_MISMATCH), ret, flags);
  // 3: default trust (bundle): a root that is not in the bundle
  flags = 0;
  ret = mbedtls_x509_crt_verify(&leaf, &g_placeholder, nullptr, "bobo-tls-test.local", &flags, verifyCb,
                                const_cast<uint8_t*>(bobo_x509_crt_bundle));
  check("bundle, unknown root -> reject", ret != 0, ret, flags);
  // 4: default trust (bundle): ISRG Root X1 (the first of BoBo Cloud's pinned roots) found in the bundle by its
  // issuer name, signature checked with the bundle's key
  const int pp = parse(pinned, support::TRUST_ROOTS);
  int n = 0;
  for (const mbedtls_x509_crt* c = &pinned; c && c->raw.p; c = c->next) ++n;
  check("BoBo Cloud pinned roots parse (4)", pp == 0 && n == 4, pp, static_cast<uint32_t>(n));
  mbedtls_x509_crt_init(&isrg);
  mbedtls_x509_crt_parse_der(&isrg, pinned.raw.p, pinned.raw.len);
  flags = 0;
  ret = mbedtls_x509_crt_verify(&isrg, &g_placeholder, nullptr, nullptr, &flags, verifyCb,
                                const_cast<uint8_t*>(bobo_x509_crt_bundle));
  check("bundle, ISRG Root X1 chain -> accept", ret == 0 && flags == 0, ret, flags);
  // 5: the test leaf against BoBo Cloud's pinned roots -> reject (pinning: only those 4)
  flags = 0;
  ret = mbedtls_x509_crt_verify(&leaf, &pinned, nullptr, "bobo-tls-test.local", &flags, verifyCb, nullptr);
  check("BoBo Cloud pinned roots, foreign chain -> reject", ret != 0, ret, flags);
  // 6: expired leaf: rejected once the clock is set (> 2025-01-01), its date ignored before
  flags = 0;
  ret = mbedtls_x509_crt_verify(&expired, &root, nullptr, "bobo-tls-test.local", &flags, verifyCb, nullptr);
  const bool clockSet = time(nullptr) >= kClockSet;
  check(clockSet ? "expired leaf, clock set -> reject" : "expired leaf, clock not set -> date ignored",
        clockSet ? (ret != 0 && (flags & MBEDTLS_X509_BADCERT_EXPIRED)) : ret == 0, ret, flags);
  // 7: a pinned root that does not parse fails (SecureClient then refuses the connection: no bundle fallback)
  static char broken[sizeof(kTestRootPem)];
  memcpy(broken, kTestRootPem, sizeof(broken));
  broken[80] = broken[80] == 'A' ? 'B' : 'A';
  mbedtls_x509_crt bad;
  const int pb = parse(bad, broken);
  check("corrupted pinned root -> parse error", pb != 0, pb, 0);
  for (mbedtls_x509_crt* c : {&root, &leaf, &expired, &pinned, &isrg, &bad}) mbedtls_x509_crt_free(c);
  rt_kprintf("[TLS] selftest: %s (%d failed), clock %ld\n", failed ? "FAIL" : "PASS", failed,
             static_cast<long>(time(nullptr)));
  return failed;
}

extern "C" size_t bobo_tls_peak(void) { return g_tlsPeak.load(); }
extern "C" void bobo_tls_peak_reset(void) { g_tlsPeak.store(g_tlsLive.load()); }

namespace freeink {

bool SecureClient::tls13Available() { return false; }  // mbedTLS 2.28: TLS 1.2 at most (STEP8-NET section 8)

SecureClient::~SecureClient() { stop(); }

void SecureClient::setCACert(const char* rootCA) {
  _rootCA = rootCA;
  _insecure = false;
}
void SecureClient::setCABundle() {
  _rootCA = nullptr;
  _insecure = false;
}
// No insecure mode on this backend (as the ESP32 mbedTLS one): still verified against the bundle.
void SecureClient::setInsecure() { _insecure = true; }

bool SecureClient::abortRequested() {
  if (!_shouldAbort || !_shouldAbort()) return false;
  _aborted = true;
  return true;
}

int SecureClient::connectWithMethod(const char* host, uint16_t port, void*, const char* label) {
  const uint32_t started = nowMs();
  stop();
  if (abortRequested()) return 0;
  const uint32_t timeoutMs = getTimeout() ? static_cast<uint32_t>(getTimeout()) : 10000;
  _transport.setConnectionTimeout(timeoutMs);
  _transport.setTimeout(timeoutMs);
  _tcpConnected = false;
  if (!_transport.connect(host, port)) {
    LOG_ERR("TLS", "TCP connect failed (%s): port %u", label, static_cast<unsigned>(port));
    return 0;
  }
  _tcpConnected = true;
  const uint32_t tcpMs = nowMs() - started;
  if (abortRequested()) {
    _transport.stop();
    return 0;
  }
  if (testStallTake()) {
    // bobo_tlsstall: a server that takes the connection and never answers. Nothing is sent; only the caller's
    // abort or this connection's timeout ends it, exactly as the handshake loop below would.
    LOG_INF("TLS", "test stall (%s): no handshake, until the caller aborts or %lu ms", label,
            static_cast<unsigned long>(timeoutMs));
    const uint32_t until = nowMs() + timeoutMs;
    while (static_cast<int32_t>(nowMs() - until) < 0) {
      if (abortRequested()) {
        LOG_INF("TLS", "handshake aborted by caller (%s, test stall, %lu ms)", label,
                static_cast<unsigned long>(nowMs() - started));
        _transport.stop();
        return 0;
      }
      rt_thread_mdelay(20);
    }
    LOG_ERR("TLS", "handshake timeout (%s, test stall)", label);
    _transport.stop();
    return 0;
  }
  auto* s = static_cast<Session*>(tlsCalloc(1, sizeof(Session)));
  if (!s) {
    LOG_ERR("TLS", "out of memory");
    _transport.stop();
    return 0;
  }
  _ssl = s;
  s->fd = _transport.fd();
  mbedtls_ssl_init(&s->ssl);
  mbedtls_ssl_config_init(&s->conf);
  mbedtls_x509_crt_init(&s->roots);
  mbedtls_ctr_drbg_init(&s->drbg);
  mbedtls_entropy_init(&s->entropy);
  static const char kPers[] = "bobo-tls";
  int ret = mbedtls_ctr_drbg_seed(&s->drbg, mbedtls_entropy_func, &s->entropy,
                                  reinterpret_cast<const unsigned char*>(kPers), sizeof(kPers) - 1);
  if (ret == 0)
    ret = mbedtls_ssl_config_defaults(&s->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                      MBEDTLS_SSL_PRESET_DEFAULT);
  if (ret != 0) {
    LOG_ERR("TLS", "setup failed: -0x%x", static_cast<unsigned>(-ret));
    stop();
    return 0;
  }
  mbedtls_ssl_conf_rng(&s->conf, mbedtls_ctr_drbg_random, &s->drbg);
  mbedtls_ssl_conf_authmode(&s->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
  mbedtls_ssl_conf_min_version(&s->conf, MBEDTLS_SSL_MAJOR_VERSION_3, MBEDTLS_SSL_MINOR_VERSION_3);  // TLS 1.2
  const bool pinned = _rootCA && !_insecure;
  if (pinned) {
    // Exactly these roots; one that does not parse fails the connection (no fallback to the bundle).
    ret = mbedtls_x509_crt_parse(&s->roots, reinterpret_cast<const unsigned char*>(_rootCA), strlen(_rootCA) + 1);
    if (ret != 0) {
      LOG_ERR("TLS", "CA load failed: %d", ret);
      stop();
      return 0;
    }
    mbedtls_ssl_conf_ca_chain(&s->conf, &s->roots, nullptr);
    mbedtls_ssl_conf_verify(&s->conf, verifyCb, nullptr);
  } else {
    mbedtls_ssl_conf_ca_chain(&s->conf, &g_placeholder, nullptr);
    mbedtls_ssl_conf_verify(&s->conf, verifyCb, const_cast<uint8_t*>(bobo_x509_crt_bundle));
  }
  if ((ret = mbedtls_ssl_setup(&s->ssl, &s->conf)) != 0 || (ret = mbedtls_ssl_set_hostname(&s->ssl, host)) != 0) {
    LOG_ERR("TLS", "setup failed: -0x%x", static_cast<unsigned>(-ret));
    stop();
    return 0;
  }
  mbedtls_ssl_set_bio(&s->ssl, s, bioSend, bioRecv, nullptr);
  const uint32_t deadline = nowMs() + timeoutMs;
  while ((ret = mbedtls_ssl_handshake(&s->ssl)) != 0) {
    if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
      const uint32_t flags = mbedtls_ssl_get_verify_result(&s->ssl);
      LOG_ERR("TLS", "handshake failed (%s): -0x%x verify 0x%lx", label, static_cast<unsigned>(-ret),
              static_cast<unsigned long>(flags));
      stop();
      return 0;
    }
    if (abortRequested()) {
      LOG_INF("TLS", "handshake aborted by caller (%s)", label);
      stop();
      return 0;
    }
    if (static_cast<int32_t>(nowMs() - deadline) >= 0) {
      LOG_ERR("TLS", "handshake timeout (%s)", label);
      stop();
      return 0;
    }
    waitIo(s->fd, ret == MBEDTLS_ERR_SSL_WANT_WRITE, 20);
  }
  _connected = true;
  LOG_INF("TLS", "handshake ok (%s): %s %s in %lu ms (tcp %lu ms, %s)", label,
          mbedtls_ssl_get_version(&s->ssl), mbedtls_ssl_get_ciphersuite(&s->ssl),
          static_cast<unsigned long>(nowMs() - started), static_cast<unsigned long>(tcpMs),
          pinned ? "pinned roots" : "bundle");
  return 1;
}

int SecureClient::connect(const char* host, uint16_t port) {
  _aborted = false;
  if (!host || !*host) return 0;
  return connectWithMethod(host, port, nullptr, "mbedtls");
}

int SecureClient::connect(IPAddress ip, uint16_t port) {
  char host[16];
  snprintf(host, sizeof(host), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
  return connect(host, port);
}

size_t SecureClient::write(const uint8_t* buf, size_t size) {
  if (!_connected || !_ssl) return 0;
  Session* s = S(_ssl);
  size_t done = 0;
  const uint32_t deadline = nowMs() + (getTimeout() ? static_cast<uint32_t>(getTimeout()) : 10000);
  while (done < size) {
    const int n = mbedtls_ssl_write(&s->ssl, buf + done, size - done);
    if (n > 0) {
      done += static_cast<size_t>(n);
    } else if ((n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) &&
               static_cast<int32_t>(nowMs() - deadline) < 0) {
      waitIo(s->fd, n == MBEDTLS_ERR_SSL_WANT_WRITE, 20);
    } else {
      _connected = false;
      break;
    }
  }
  return done;
}

int SecureClient::read(uint8_t* buf, size_t size) {
  if (!_connected || !_ssl) return -1;
  Session* s = S(_ssl);
  if (mbedtls_ssl_get_bytes_avail(&s->ssl) == 0 && socketPending(s->fd) == 0) {
    if (socketClosed(s->fd)) {
      _connected = false;
      return -1;
    }
    return 0;
  }
  const int n = mbedtls_ssl_read(&s->ssl, buf, size);
  if (n > 0) return n;
  if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) return 0;
  // 0 / close_notify is a clean close; anything else a stream error.
  if (n != 0 && n != MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)
    LOG_ERR("TLS", "read failed: -0x%x", static_cast<unsigned>(-n));
  _connected = false;
  return (n == 0 || n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) ? 0 : -1;
}

int SecureClient::available() {
  if (!_connected || !_ssl) return 0;
  Session* s = S(_ssl);
  return static_cast<int>(mbedtls_ssl_get_bytes_avail(&s->ssl)) + socketPending(s->fd);
}

void SecureClient::stop() {
  if (_ssl) {
    Session* s = S(_ssl);
    if (_connected) mbedtls_ssl_close_notify(&s->ssl);
    mbedtls_ssl_free(&s->ssl);
    mbedtls_ssl_config_free(&s->conf);
    mbedtls_x509_crt_free(&s->roots);
    mbedtls_ctr_drbg_free(&s->drbg);
    mbedtls_entropy_free(&s->entropy);
    tlsFree(s);
    _ssl = nullptr;
  }
  _transport.stop();
  _connected = false;
}

uint8_t SecureClient::connected() {
  if (!_connected || !_ssl) return 0;
  if (available() > 0) return 1;  // data still buffered after the peer closed counts: callers drain it
  if (socketClosed(S(_ssl)->fd)) {
    _connected = false;
    return 0;
  }
  return 1;
}

size_t SecureClient::write(uint8_t b) { return write(&b, 1); }
int SecureClient::read() {
  uint8_t b;
  return read(&b, 1) == 1 ? b : -1;
}
int SecureClient::peek() { return -1; }
void SecureClient::flush() {}

}  // namespace freeink

static void bobo_tlsstall(int argc, char** argv) {
  if (argc > 1) {
    const int n = atoi(argv[1]);
    g_testStall.store(n < 0 ? 0 : n > 20 ? 20 : n);
  }
  rt_kprintf("BOBO_TLS stall: the next %d TLS connection(s) take TCP and never get a handshake\n", g_testStall.load());
}
MSH_CMD_EXPORT(bobo_tlsstall, test: next N TLS connections stall after TCP connect: bobo_tlsstall [N]);
