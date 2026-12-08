// bobo-sifli SF-GAPS: arduino-esp32's HashBuilder / MD5Builder / SHA1Builder (shim/gaps) on SiFli. MD5 is RFC 1321
// in portable C++ (arduino-esp32 uses the ROM's MD5; the SF32LB57 crypto engine has no MD5); SHA-1 is the one BoBo
// already links (app/crypto_sifli.cpp). Self-test vectors (RFC 1321 A.5, FIPS 180-1): bobo_gaps hash.
#include <HashBuilder.h>
#include <MD5Builder.h>
#include <SHA1Builder.h>
#include <mbedtls/sha1.h>

#include <cstdio>
#include <cstring>

namespace {
constexpr uint32_t kK[64] = {
    0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
    0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
    0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
    0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
    0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
    0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
    0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
    0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
constexpr uint8_t kS[16] = {7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21};

inline uint32_t rol(uint32_t x, unsigned c) { return (x << c) | (x >> (32 - c)); }

void md5Block(uint32_t st[4], const uint8_t* p) {
  uint32_t m[16];
  for (int i = 0; i < 16; ++i)
    m[i] = static_cast<uint32_t>(p[4 * i]) | (static_cast<uint32_t>(p[4 * i + 1]) << 8) |
           (static_cast<uint32_t>(p[4 * i + 2]) << 16) | (static_cast<uint32_t>(p[4 * i + 3]) << 24);
  uint32_t a = st[0], b = st[1], c = st[2], d = st[3];
  for (int i = 0; i < 64; ++i) {
    uint32_t f;
    int g;
    if (i < 16) {
      f = (b & c) | (~b & d);
      g = i;
    } else if (i < 32) {
      f = (d & b) | (~d & c);
      g = (5 * i + 1) & 15;
    } else if (i < 48) {
      f = b ^ c ^ d;
      g = (3 * i + 5) & 15;
    } else {
      f = c ^ (b | ~d);
      g = (7 * i) & 15;
    }
    f = f + a + kK[i] + m[g];
    a = d;
    d = c;
    c = b;
    b = b + rol(f, kS[(i >> 4) * 4 + (i & 3)]);
  }
  st[0] += a;
  st[1] += b;
  st[2] += c;
  st[3] += d;
}

int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}
}  // namespace

// --- HashBuilder ------------------------------------------------------------------------------------------------

void HashBuilder::bytes2hex(char* out, size_t maxLen, const uint8_t* data, size_t len) {
  static const char kHex[] = "0123456789abcdef";
  if (!out || !maxLen) return;
  size_t o = 0;
  for (size_t i = 0; i < len && o + 2 < maxLen; ++i) {
    out[o++] = kHex[data[i] >> 4];
    out[o++] = kHex[data[i] & 15];
  }
  out[o] = 0;
}

String HashBuilder::bytes2hex(const uint8_t* data, size_t len) {
  char buf[2 * 64 + 1];
  if (len > 64) len = 64;
  bytes2hex(buf, sizeof(buf), data, len);
  return String(buf);
}

size_t HashBuilder::hex2bytes(uint8_t* out, size_t maxLen, const char* in) {
  size_t n = 0;
  if (!in) return 0;
  while (in[0] && in[1] && n < maxLen) {
    const int hi = hexVal(in[0]), lo = hexVal(in[1]);
    if (hi < 0 || lo < 0) break;
    out[n++] = static_cast<uint8_t>((hi << 4) | lo);
    in += 2;
  }
  return n;
}

void HashBuilder::addHexString(const char* data) {
  uint8_t buf[64];
  if (!data) return;
  while (*data) {
    const size_t n = hex2bytes(buf, sizeof(buf), data);
    if (!n) break;
    add(buf, n);
    data += 2 * n;
  }
}

bool HashBuilder::addStream(Stream& stream, const size_t maxLen) {
  uint8_t buf[256];
  size_t left = maxLen;
  while (left) {
    const size_t want = left < sizeof(buf) ? left : sizeof(buf);
    const size_t got = stream.readBytes(reinterpret_cast<char*>(buf), want);
    if (!got) return false;  // arduino-esp32: a short stream is a failure
    add(buf, got);
    left -= got;
  }
  return true;
}

// --- MD5Builder -------------------------------------------------------------------------------------------------

void MD5Builder::begin() {
  state_[0] = 0x67452301;
  state_[1] = 0xefcdab89;
  state_[2] = 0x98badcfe;
  state_[3] = 0x10325476;
  bits_ = 0;
  bufLen_ = 0;
  memset(digest_, 0, sizeof(digest_));
}

void MD5Builder::add(const uint8_t* data, size_t len) {
  if (!data) return;
  bits_ += static_cast<uint64_t>(len) * 8;
  while (len) {
    const size_t n = (64 - bufLen_) < len ? (64 - bufLen_) : len;
    memcpy(buf_ + bufLen_, data, n);
    bufLen_ += n;
    data += n;
    len -= n;
    if (bufLen_ == 64) {
      md5Block(state_, buf_);
      bufLen_ = 0;
    }
  }
}

void MD5Builder::calculate() {
  const uint64_t bits = bits_;
  buf_[bufLen_++] = 0x80;
  if (bufLen_ > 56) {
    memset(buf_ + bufLen_, 0, 64 - bufLen_);
    md5Block(state_, buf_);
    bufLen_ = 0;
  }
  memset(buf_ + bufLen_, 0, 56 - bufLen_);
  for (int i = 0; i < 8; ++i) buf_[56 + i] = static_cast<uint8_t>(bits >> (8 * i));
  md5Block(state_, buf_);
  bufLen_ = 0;
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j) digest_[4 * i + j] = static_cast<uint8_t>(state_[i] >> (8 * j));
}

void MD5Builder::getBytes(uint8_t* output) { memcpy(output, digest_, kHashSize); }

void MD5Builder::getChars(char* output) { bytes2hex(output, kHashSize * 2 + 1, digest_, kHashSize); }

String MD5Builder::toString() {
  char out[kHashSize * 2 + 1];
  getChars(out);
  return String(out);
}

// --- SHA1Builder ------------------------------------------------------------------------------------------------

void SHA1Builder::begin() {
  data_.clear();
  memset(digest_, 0, sizeof(digest_));
}

void SHA1Builder::add(const uint8_t* data, size_t len) {
  if (data && len) data_.append(reinterpret_cast<const char*>(data), len);
}

void SHA1Builder::calculate() {
  mbedtls_sha1(reinterpret_cast<const unsigned char*>(data_.data()), data_.size(), digest_);
  data_.clear();
}

void SHA1Builder::getBytes(uint8_t* output) { memcpy(output, digest_, kHashSize); }

void SHA1Builder::getChars(char* output) { bytes2hex(output, kHashSize * 2 + 1, digest_, kHashSize); }

String SHA1Builder::toString() {
  char out[kHashSize * 2 + 1];
  getChars(out);
  return String(out);
}

// --- self-test (console) -----------------------------------------------------------------------------------------

namespace gaps {
// RFC 1321 A.5 and FIPS 180-1 vectors; returns the number of failures.
int hashSelfTest(void (*say)(const char*)) {
  struct V {
    const char* in;
    const char* md5;
  };
  static const V kMd5[] = {
      {"", "d41d8cd98f00b204e9800998ecf8427e"},
      {"a", "0cc175b9c0f1b6a831c399e269772661"},
      {"abc", "900150983cd24fb0d6963f7d28e17f72"},
      {"message digest", "f96b697d7cb7938d525a2f31aaf161d0"},
      {"abcdefghijklmnopqrstuvwxyz", "c3fcd3d76192e4007dfb496cca67e13b"},
      {"12345678901234567890123456789012345678901234567890123456789012345678901234567890",
       "57edf4a22be3c955ac49da2e2107b67a"},
  };
  int fail = 0;
  char line[96];
  for (const auto& v : kMd5) {
    MD5Builder m;
    m.begin();
    m.add(v.in);
    m.calculate();
    const bool ok = m.toString() == String(v.md5);
    if (!ok) ++fail;
    snprintf(line, sizeof(line), "md5 len=%u %s", static_cast<unsigned>(strlen(v.in)), ok ? "ok" : "FAIL");
    say(line);
  }
  SHA1Builder s;
  s.begin();
  s.add("abc");
  s.calculate();
  const bool ok = s.toString() == String("a9993e364706816aba3e25717850c26c9cd0d89d");
  if (!ok) ++fail;
  say(ok ? "sha1 abc ok" : "sha1 abc FAIL");
  return fail;
}
}  // namespace gaps
