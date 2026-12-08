// bobo-sifli SF-NET (step 8): src/mcp/McpHttp.h (= bobo::net::https) on SiFli - BoBo Cloud API, the app store,
// remote MCP servers and ELF apps call this. Same contract as the ESP32 implementation (src/mcp/McpHttp.cpp,
// esp_http_client), on SecureNet's SecureHttpClient over the SiFli TLS client (tls_sifli.cpp):
//   - "GET"/"POST" only, https:// only, never follows a redirect (a 3xx is the caller's), verified against the
//     certificate bundle with the host name;
//   - a request holds a Wi-Fi lease and waits up to 15 s for the link (it brings the radio up), and counts as a
//     Transfer (no modem power save meanwhile);
//   - refused below 12 KiB free / 4 KiB largest block of internal RAM (TLS itself is in PSRAM on SiFli);
//   - one parked keep-alive connection, reused within 4 s for the same host and radio generation, closed by
//     closeIdle() (NetworkStartup, before the link goes down) and trimIdle();
//   - logs no URL component, header or payload.
// SiFli difference: a streamed request body (httpStreamBody) is collected in PSRAM first and then sent (the ESP32
// version stages it through its 2 KiB buffer to save internal RAM; SiFli's PSRAM has room).
#include <mcp/McpHttp.h>

#include <Logging.h>
#include <SecureHttpClient.h>
#include <bobo/mem.h>
#include <bobo/os.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <strings.h>

#include "NetworkStartup.h"

bool bobo_sifli_identity_per_chip();  // app/identity_sifli.cpp (SF-INT)

namespace mcp {
namespace {

constexpr size_t kMinInternalFree = 12 * 1024;
constexpr size_t kMinInternalBlock = 4 * 1024;
constexpr uint32_t kWifiWaitMs = 15000;
constexpr uint32_t kReuseMs = 4000;
constexpr size_t kParkMinInternal = 40 * 1024;

struct Parked {
  freeink::SecureHttpClient* client = nullptr;
  std::string host;
  uint32_t at = 0;
  uint32_t generation = 0;
};
std::mutex parkControl;
Parked parked;
unsigned opened = 0, reused = 0;

uint32_t nowMs() { return bobo::os::now_ms(); }

void dispose(freeink::SecureHttpClient* c) {
  if (!c) return;
  c->end();
  delete c;
}

Parked take(const std::string& host) {
  Parked out;
  {
    std::lock_guard<std::mutex> lock(parkControl);
    std::swap(out, parked);
  }
  if (out.client && (out.host != host || nowMs() - out.at >= kReuseMs ||
                     out.generation != NetworkStartup::radioGeneration())) {
    dispose(out.client);
    out.client = nullptr;
  }
  return out;
}

void park(freeink::SecureHttpClient* c, const std::string& host) {
  Parked old;
  {
    std::lock_guard<std::mutex> lock(parkControl);
    old = parked;
    parked.client = c;
    parked.host = host;
    parked.at = nowMs();
    parked.generation = NetworkStartup::radioGeneration();
  }
  dispose(old.client);
}

}  // namespace

void closeIdle() {
  Parked old;
  unsigned newCount, reuseCount;
  {
    std::lock_guard<std::mutex> lock(parkControl);
    std::swap(old, parked);
    newCount = opened;
    reuseCount = reused;
    opened = reused = 0;
  }
  dispose(old.client);
  if (newCount || reuseCount) LOG_INF("MCP", "HTTPS this session: %u new, %u kept-alive", newCount, reuseCount);
}

void trimIdle(const bool all) {
  Parked old;
  {
    std::lock_guard<std::mutex> lock(parkControl);
    if (!parked.client) return;
    if (!all && nowMs() - parked.at < kReuseMs && bobo::mem::free_size(bobo::mem::Internal) >= kParkMinInternal)
      return;
    std::swap(old, parked);
  }
  dispose(old.client);
}

bool httpStreamBody(const char* method, const std::string& url, const std::vector<HttpHeader>& headers,
                    const size_t contentLength, const BodyFn& body, const int timeoutMs, const DataFn& onData,
                    const HeaderFn& onHeader, int& status) {
  status = 0;
  const bool post = method && !strcmp(method, "POST");
  if (!method || (!post && strcmp(method, "GET") != 0)) {
    LOG_ERR("MCP", "unsupported HTTP method");
    return false;
  }
  if (strncmp(url.c_str(), "https://", 8) != 0) {
    LOG_ERR("MCP", "HTTP failed: HTTPS required");
    return false;
  }
  {
    // SF-INT: BoBo Cloud's device-identified calls (check-in, sign-in, AI account, device APIs). Held (a) at build time
    // until BOBO_SIFLI_CLOUD_DEVICE_API=1 (the check-in reports chip/board as the 4.7" until the shared code has a SiFli board tag), and
    // (b) on any start without the per-chip identity (app/identity_sifli.cpp: UID unreadable or the card migration
    // incomplete) - never check in as the one fixed ID every old SiFli board shared. Public endpoints pass.
    const bool deviceApi = url.find("/api/device/") != std::string::npos ||
                           url.find("/api/oauth/device/") != std::string::npos || url.find("/api/ai/") != std::string::npos;
#if defined(BOBO_SIFLI_CLOUD_DEVICE_API) && BOBO_SIFLI_CLOUD_DEVICE_API
    const bool allowed = ::bobo_sifli_identity_per_chip();
#else
    const bool allowed = false;
#endif
    if (deviceApi && !allowed) {
      LOG_ERR("MCP", "BoBo Cloud device API held on SiFli (no per-chip identity this start, or N13/N9 build switch)");
      return false;
    }
  }
  NetworkStartup::WifiLease wifi;
  if (!wifi.wait(kWifiWaitMs)) {
    LOG_ERR("MCP", "HTTP failed: wifi disconnected");
    return false;
  }
  const size_t internalFree = bobo::mem::free_size(bobo::mem::Internal);
  const size_t internalBlock = bobo::mem::largest_free_block(bobo::mem::Internal);
  if (internalFree < kMinInternalFree || internalBlock < kMinInternalBlock) {
    LOG_ERR("MCP", "not enough internal RAM for HTTPS (free %u, block %u)", static_cast<unsigned>(internalFree),
            static_cast<unsigned>(internalBlock));
    return false;
  }
  // The request body, pulled in <= 2 KiB chunks like the ESP32 version.
  std::string payload;
  if (contentLength) {
    payload.resize(contentLength);
    size_t got = 0;
    while (got < contentLength) {
      const size_t want = std::min<size_t>(contentLength - got, 2048);
      const int n = body ? body(reinterpret_cast<uint8_t*>(&payload[got]), want) : -1;
      if (n <= 0 || static_cast<size_t>(n) > want) {
        LOG_ERR("MCP", "HTTP %s failed (stage=body)", post ? "POST" : "GET");
        return false;
      }
      got += static_cast<size_t>(n);
    }
  }
  NetworkStartup::Transfer transfer;

  const size_t hostStart = url.find("://") + 3;
  const size_t hostEnd = url.find_first_of("/?#", hostStart);
  const std::string host =
      url.substr(hostStart, hostEnd == std::string::npos ? std::string::npos : hostEnd - hostStart);
  Parked kept = take(host);
  freeink::SecureHttpClient* c = kept.client;
  const bool reuse = c != nullptr;
  if (!c) c = new (std::nothrow) freeink::SecureHttpClient();
  if (!c) {
    LOG_ERR("MCP", "HTTP failed: client allocation");
    return false;
  }
  {
    std::lock_guard<std::mutex> lock(parkControl);
    ++(reuse ? reused : opened);
  }
  c->setCABundle();
  c->setFollowRedirects(0);
  c->setReuse(true);
  c->setTimeout(timeoutMs > 0 ? static_cast<uint32_t>(timeoutMs) : 15000);
  c->setUserAgent("BoBo/" CROSSPOINT_VERSION);
  c->setProgressCallback(nullptr);
  if (!c->begin(url)) {
    dispose(c);
    LOG_ERR("MCP", "HTTP %s failed (stage=url)", post ? "POST" : "GET");
    return false;
  }
  for (const auto& h : headers) c->addHeader(h.name, h.value);
  bool headersDelivered = false;
  bool callbackStopped = false;
  auto deliverHeaders = [&] {
    if (headersDelivered) return;
    headersDelivered = true;
    if (!onHeader) return;
    for (const auto& kv : c->getHeaders()) onHeader(kv.first.c_str(), kv.second.c_str());
  };
  const int code = c->sendRequest(
      post ? "POST" : "GET", reinterpret_cast<const uint8_t*>(payload.data()), payload.size(),
      [&](const uint8_t* data, size_t len) {
        deliverHeaders();
        if (onData && !onData(data, len)) {
          callbackStopped = true;
          return false;
        }
        return true;
      });
  if (code > 0) deliverHeaders();
  status = code > 0 ? code : 0;
  const bool ok = code > 0 && !callbackStopped && c->responseComplete();
  const char* failure = code <= 0 ? "connect" : callbackStopped ? "callback" : !c->responseComplete() ? "read" : "";
  if (ok && bobo::mem::free_size(bobo::mem::Internal) >= kParkMinInternal && !NetworkStartup::exclusive())
    park(c, host);
  else
    dispose(c);
  // No URL component, header or payload in the log, even on malformed input.
  if (!ok)
    LOG_ERR("MCP", "HTTP %s failed (stage=%s, status=%d)", post ? "POST" : "GET", failure, status);
  return ok;
}

bool httpStream(const char* method, const std::string& url, const std::vector<HttpHeader>& headers,
                const std::string& body, const int timeoutMs, const DataFn& onData, const HeaderFn& onHeader,
                int& status) {
  size_t offset = 0;
  const BodyFn copy = [&body, &offset](uint8_t* buf, const size_t cap) {
    const size_t n = std::min(cap, body.size() - offset);
    memcpy(buf, body.data() + offset, n);
    offset += n;
    return static_cast<int>(n);
  };
  return httpStreamBody(method, url, headers, body.size(), copy, timeoutMs, onData, onHeader, status);
}

bool httpRequest(const char* method, const std::string& url, const std::vector<HttpHeader>& headers,
                 const std::string& body, const size_t cap, const int timeoutMs, HttpResponse& out) {
  out = HttpResponse{};
  const auto onData = [&out, cap](const uint8_t* data, size_t len) {
    const size_t room = cap > out.body.size() ? cap - out.body.size() : 0;
    if (len > room) out.truncated = true;
    out.body.append(reinterpret_cast<const char*>(data), std::min(len, room));
    return true;
  };
  const HeaderFn onHeader = [&out](const char* name, const char* value) {
    if (!strcasecmp(name, "Content-Type"))
      out.contentType = value;
    else if (!strcasecmp(name, "Mcp-Session-Id"))
      out.sessionId = value;
  };
  return httpStream(method, url, headers, body, timeoutMs, onData, onHeader, out.status);
}

// src/mcp/HttpLogPrivacy.cpp's question on SiFli (ElfHostApi reports it to apps as BOBO_CAP_HTTP_LOG_PRIVACY): is
// anything on the HTTP path able to log a URL component, header or payload? ESP32 has to silence ESP-IDF's tagged
// logs first. SiFli has none of those: SecureNet's headers log nothing, this file / tls_sifli.cpp / wifi_sifli.cpp
// log no host, URL or payload, mbedTLS and lwIP debug output is compiled out, and RT-WLAN's SSID lines are compiled
// out (project-ab/SConstruct). Nothing to switch off, so: yes.
bool ensureHttpLogPrivacy() { return true; }

}  // namespace mcp
