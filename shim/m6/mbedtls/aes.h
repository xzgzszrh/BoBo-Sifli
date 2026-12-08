// bobo-sifli shim (SF-M6): mbedtls 3.x AES API (CryptoPsa: CBC decrypt). Implementation: app/crypto_sifli.cpp.
#pragma once
#include <cstddef>
#include <cstdint>
#define MBEDTLS_AES_ENCRYPT 1
#define MBEDTLS_AES_DECRYPT 0
typedef struct mbedtls_aes_context {
  int nr;
  size_t rk_offset;
  uint32_t buf[68];
} mbedtls_aes_context;
void mbedtls_aes_init(mbedtls_aes_context* ctx);
void mbedtls_aes_free(mbedtls_aes_context* ctx);
int mbedtls_aes_setkey_enc(mbedtls_aes_context* ctx, const unsigned char* key, unsigned int keybits);
int mbedtls_aes_setkey_dec(mbedtls_aes_context* ctx, const unsigned char* key, unsigned int keybits);
int mbedtls_aes_crypt_cbc(mbedtls_aes_context* ctx, int mode, size_t length, unsigned char iv[16], const unsigned char* input, unsigned char* output);
