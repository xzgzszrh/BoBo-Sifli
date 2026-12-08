// bobo-sifli SF-NET (step 8): SiFli backend = the ESP32 backend of port/step8-net 68b17bcc (copied; differences marked
// 'SiFli:'). It can be the same because SiFli compiles the same objects under the same names: src/NetworkStartup.cpp
// unchanged, Arduino's WiFi/WiFiClient (app/net/wifi_sifli.cpp, wifi_client_sifli.cpp), SecureNet's SecureClient
// (app/net/tls_sifli.cpp) with its header-only HTTP, mcp::http* (app/net/https_sifli.cpp).
// bobo-hal ESP32 backend for <bobo/net_http.h>: freeink-sdk SecureNet, unchanged - SecureClient.cpp (wolfSSL on
// the S3 build, ESP-IDF esp-tls on the S31 build), SecureHttpClient.h and ResumableFetch.h (header-only). Types are
// aliases and fetch() has the exact signature of the function it calls, always inlined, so a converted call site
// (argument conversions included) compiles to the call it replaced. Included at the end of <bobo/net_http.h>.
#pragma once

#include <ResumableFetch.h>

#include <functional>
#include <string>
#include <type_traits>

namespace bobo::net {

using TlsClient = ::freeink::SecureClient;
using HttpClient = ::freeink::SecureHttpClient;
using FetchOptions = ::freeink::FetchOptions;
using FetchSink = ::freeink::FetchSink;
using FetchResult = ::freeink::FetchResult;

BOBO_INLINE FetchResult fetch(const std::string& startUrl, const FetchOptions& options,
                              const std::function<void(HttpClient&, bool sameOrigin)>& configure, const FetchSink& sink,
                              const HttpClient::AbortCallback& shouldAbort = nullptr) {
  return ::freeink::fetchResumable(startUrl, options, configure, sink, shouldAbort);
}
BOBO_INLINE std::string fetchOrigin(const std::string& url) { return ::freeink::fetchOrigin(url); }

}  // namespace bobo::net

// Compile-time proof that the types are the SDK's own (no code or data is emitted).
static_assert(std::is_same_v<bobo::net::HttpClient, freeink::SecureHttpClient>, "HttpClient is SecureHttpClient");
static_assert(std::is_same_v<bobo::net::TlsClient, freeink::SecureClient>, "TlsClient is SecureClient");
