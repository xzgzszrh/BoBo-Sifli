// bobo-sifli shim (SF-INT): ESP-IDF's certificate-bundle attach hook. SiFli's TLS client (app/net/tls_sifli.cpp)
// verifies against the same bundle file (third_party/esp-crt-bundle) by default; this function only exists so that
// callers passing it compile unchanged.
#pragma once

#include "esp_err.h"

esp_err_t esp_crt_bundle_attach(void* conf);
