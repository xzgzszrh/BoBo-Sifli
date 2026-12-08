// bobo-sifli SF-INT: ESP-IDF's tcp_transport (SSL) names on SiFli, for src/ai/WsClient.cpp (bobo::net::WsClient = the
// AI voice sessions' RFC 6455 client) compiled unchanged. One transport = one freeink::SecureClient (SF-NET's TLS on
// mbedTLS 2.28 + an lwIP socket, app/net/tls_sifli.cpp): certificate bundle + host name verified, TLS 1.2, TLS memory
// in PSRAM - the same decisions as every other BoBo https connection on SiFli. SecureClient reads never block, so the
// timed calls wait in 2 ms steps (records mbedTLS already decrypted count as readable, as ESP-IDF's poll_read).
// Logs carry no host name or payload (WsClient itself logs host:port on failure, as on ESP32).
#include <SecureClient.h>
#include <esp_transport_ssl.h>
#include <rtthread.h>

#include <new>

struct esp_transport_item_t {
  freeink::SecureClient client;
};

namespace {
constexpr uint32_t kStepMs = 2;
uint32_t nowMs() { return static_cast<uint32_t>(rt_tick_get_millisecond()); }
bool expired(uint32_t deadline) { return static_cast<int32_t>(nowMs() - deadline) >= 0; }
}  // namespace

esp_err_t esp_crt_bundle_attach(void*) { return ESP_OK; }

esp_transport_handle_t esp_transport_ssl_init(void) { return new (std::nothrow) esp_transport_item_t(); }

void esp_transport_ssl_crt_bundle_attach(esp_transport_handle_t t, esp_err_t (*)(void*)) {
  if (t) t->client.setCABundle();
}

int esp_transport_connect(esp_transport_handle_t t, const char* host, int port, int timeout_ms) {
  if (!t || !host) return -1;
  t->client.setTimeout(timeout_ms > 0 ? static_cast<unsigned long>(timeout_ms) : 10000ul);
  return t->client.connect(host, static_cast<uint16_t>(port)) ? 0 : -1;
}

int esp_transport_read(esp_transport_handle_t t, char* buffer, int len, int timeout_ms) {
  if (!t || len <= 0) return -1;
  const uint32_t deadline = nowMs() + static_cast<uint32_t>(timeout_ms < 0 ? 0 : timeout_ms);
  for (;;) {
    const int n = t->client.read(reinterpret_cast<uint8_t*>(buffer), static_cast<size_t>(len));
    if (n > 0) return n;
    if (n < 0 || !t->client.connected()) return -1;
    if (expired(deadline)) return 0;
    rt_thread_mdelay(kStepMs);
  }
}

int esp_transport_write(esp_transport_handle_t t, const char* buffer, int len, int timeout_ms) {
  if (!t || len < 0) return -1;
  if (!len) return 0;
  t->client.setTimeout(timeout_ms > 0 ? static_cast<unsigned long>(timeout_ms) : 10000ul);
  const size_t n = t->client.write(reinterpret_cast<const uint8_t*>(buffer), static_cast<size_t>(len));
  return n ? static_cast<int>(n) : -1;
}

int esp_transport_poll_read(esp_transport_handle_t t, int timeout_ms) {
  if (!t) return -1;
  const uint32_t deadline = nowMs() + static_cast<uint32_t>(timeout_ms < 0 ? 0 : timeout_ms);
  for (;;) {
    if (t->client.available() > 0) return 1;
    if (!t->client.connected()) return -1;
    if (expired(deadline)) return 0;
    rt_thread_mdelay(kStepMs);
  }
}

int esp_transport_close(esp_transport_handle_t t) {
  if (t) t->client.stop();
  return 0;
}

int esp_transport_destroy(esp_transport_handle_t t) {
  delete t;
  return 0;
}
