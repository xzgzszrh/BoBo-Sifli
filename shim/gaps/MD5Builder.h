// bobo-sifli SF-GAPS: arduino-esp32's MD5Builder (RFC 1321) on SiFli: arduino-esp32's WebServer (digest auth, file
// ETags), KOReader sync (KOReaderDocumentId: the partial-MD5 document id KOReader computes; credentials store),
// the WeRead compatibility sync. Implementation: app/gaps/hash_builder_sifli.cpp (portable C++).
#pragma once

#include "HashBuilder.h"

class MD5Builder : public HashBuilder {
 public:
  static constexpr size_t kHashSize = 16;
  void begin() override;
  using HashBuilder::add;
  void add(const uint8_t* data, size_t len) override;
  void calculate() override;
  void getBytes(uint8_t* output) override;
  void getChars(char* output) override;
  String toString() override;
  size_t getHashSize() override { return kHashSize; }

 private:
  uint32_t state_[4] = {0, 0, 0, 0};
  uint64_t bits_ = 0;
  uint8_t buf_[64] = {};
  size_t bufLen_ = 0;
  uint8_t digest_[kHashSize] = {};
};
