// bobo-sifli SF-GAPS: arduino-esp32's SHA1Builder on SiFli (arduino-esp32 WebServer's authenticateBasicSHA1). The
// input is collected and hashed once in calculate() by the SHA-1 BoBo already links (app/crypto_sifli.cpp,
// mbedtls_sha1): WebServer hashes one password, nothing streams through it. app/gaps/hash_builder_sifli.cpp.
#pragma once

#include <string>

#include "HashBuilder.h"

class SHA1Builder : public HashBuilder {
 public:
  static constexpr size_t kHashSize = 20;
  void begin() override;
  using HashBuilder::add;
  void add(const uint8_t* data, size_t len) override;
  void calculate() override;
  void getBytes(uint8_t* output) override;
  void getChars(char* output) override;
  String toString() override;
  size_t getHashSize() override { return kHashSize; }

 private:
  std::string data_;
  uint8_t digest_[kHashSize] = {};
};
