// bobo-sifli shim (SF-M6): mbedtls 3.x SHA-1 one-shot (CryptoPsa). Implementation: app/crypto_sifli.cpp.
#pragma once
#include <cstddef>
int mbedtls_sha1(const unsigned char* input, size_t ilen, unsigned char output[20]);
