// bobo-sifli shim (SF-M6): the mbedtls 3.x SHA-256 API CryptoPsa.h names (ESP-IDF < 6 path). Declarations only;
// the implementation is bobo-sifli's (app/crypto_sifli.cpp) - TLS/mbedTLS proper comes with step 8.
#pragma once
#include <cstddef>
#include <cstdint>
typedef struct mbedtls_sha256_context {
  uint32_t total[2];
  uint32_t state[8];
  unsigned char buffer[64];
  int is224;
} mbedtls_sha256_context;
void mbedtls_sha256_init(mbedtls_sha256_context* ctx);
void mbedtls_sha256_free(mbedtls_sha256_context* ctx);
int mbedtls_sha256_starts(mbedtls_sha256_context* ctx, int is224);
int mbedtls_sha256_update(mbedtls_sha256_context* ctx, const unsigned char* input, size_t ilen);
int mbedtls_sha256_finish(mbedtls_sha256_context* ctx, unsigned char* output);
int mbedtls_sha256(const unsigned char* input, size_t ilen, unsigned char* output, int is224);
