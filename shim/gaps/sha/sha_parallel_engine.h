// bobo-sifli SF-GAPS: ESP-IDF's esp_sha() as arduinoWebSockets' ESP32 path calls it (WebSockets::acceptKey: the
// Sec-WebSocket-Accept SHA-1). SHA-1 = the one BoBo already links (app/crypto_sifli.cpp, shim/m6/mbedtls/sha1.h).
#pragma once

#include <cstddef>

#include <mbedtls/sha1.h>

typedef enum { SHA1 = 0, SHA2_224, SHA2_256, SHA2_384, SHA2_512, SHA_INVALID = -1 } esp_sha_type;

inline void esp_sha(esp_sha_type type, const unsigned char* input, size_t ilen, unsigned char* output) {
  if (type == SHA1) mbedtls_sha1(input, ilen, output);
}
