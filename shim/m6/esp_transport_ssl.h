// bobo-sifli shim (SF-INT): ESP-IDF's SSL transport constructor and bundle attach (see esp_transport.h).
#pragma once

#include "esp_crt_bundle.h"
#include "esp_transport.h"

esp_transport_handle_t esp_transport_ssl_init(void);
// SiFli: every connection is verified against the certificate bundle (app/net/tls_sifli.cpp) unless pinned roots
// are given; attaching the bundle is therefore the default, `crt_bundle_attach` is not called.
void esp_transport_ssl_crt_bundle_attach(esp_transport_handle_t t, esp_err_t (*crt_bundle_attach)(void* conf));
