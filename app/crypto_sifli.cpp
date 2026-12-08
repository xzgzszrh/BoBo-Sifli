// bobo-sifli SF-M6: the mbedtls functions BoBo's CryptoPsa / ObfuscationUtils call (ESP-IDF < 6 API, shim/m6/mbedtls):
// SHA-256 (FIPS 180-4), SHA-1 and base64, portable C++. AES (WeRead content decryption, a network feature) is not
// here: it stays a stub until step 8 brings mbedTLS / the SF32LB57 crypto engine (HAL request: bobo::crypto).
#include <mbedtls/base64.h>
#include <mbedtls/sha1.h>
#include <mbedtls/sha256.h>

#include <cstring>

namespace {
constexpr uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98,
    0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8,
    0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
    0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
    0xc67178f2};

inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
inline uint32_t rotl(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }
inline uint32_t be32(const unsigned char* p) {
  return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8 | p[3];
}
inline void put32(unsigned char* p, uint32_t v) {
  p[0] = static_cast<unsigned char>(v >> 24);
  p[1] = static_cast<unsigned char>(v >> 16);
  p[2] = static_cast<unsigned char>(v >> 8);
  p[3] = static_cast<unsigned char>(v);
}

void sha256Block(uint32_t st[8], const unsigned char* b) {
  uint32_t w[64];
  for (int i = 0; i < 16; ++i) w[i] = be32(b + 4 * i);
  for (int i = 16; i < 64; ++i) {
    const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
    const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = st[0], bb = st[1], c = st[2], d = st[3], e = st[4], f = st[5], g = st[6], h = st[7];
  for (int i = 0; i < 64; ++i) {
    const uint32_t t1 = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
    const uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & bb) ^ (a & c) ^ (bb & c));
    h = g;
    g = f;
    f = e;
    e = d + t1;
    d = c;
    c = bb;
    bb = a;
    a = t1 + t2;
  }
  st[0] += a;
  st[1] += bb;
  st[2] += c;
  st[3] += d;
  st[4] += e;
  st[5] += f;
  st[6] += g;
  st[7] += h;
}

void sha1Block(uint32_t st[5], const unsigned char* b) {
  uint32_t w[80];
  for (int i = 0; i < 16; ++i) w[i] = be32(b + 4 * i);
  for (int i = 16; i < 80; ++i) w[i] = rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
  uint32_t a = st[0], bb = st[1], c = st[2], d = st[3], e = st[4];
  for (int i = 0; i < 80; ++i) {
    uint32_t f, k;
    if (i < 20) f = (bb & c) | (~bb & d), k = 0x5A827999;
    else if (i < 40) f = bb ^ c ^ d, k = 0x6ED9EBA1;
    else if (i < 60) f = (bb & c) | (bb & d) | (c & d), k = 0x8F1BBCDC;
    else f = bb ^ c ^ d, k = 0xCA62C1D6;
    const uint32_t t = rotl(a, 5) + f + e + k + w[i];
    e = d;
    d = c;
    c = rotl(bb, 30);
    bb = a;
    a = t;
  }
  st[0] += a;
  st[1] += bb;
  st[2] += c;
  st[3] += d;
  st[4] += e;
}
}  // namespace

void mbedtls_sha256_init(mbedtls_sha256_context* ctx) { memset(ctx, 0, sizeof(*ctx)); }
void mbedtls_sha256_free(mbedtls_sha256_context* ctx) {
  if (ctx) memset(ctx, 0, sizeof(*ctx));
}
int mbedtls_sha256_starts(mbedtls_sha256_context* ctx, int is224) {
  static const uint32_t iv256[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  static const uint32_t iv224[8] = {0xc1059ed8, 0x367cd507, 0x3070dd17, 0xf70e5939,
                                    0xffc00b31, 0x68581511, 0x64f98fa7, 0xbefa4fa4};
  ctx->total[0] = ctx->total[1] = 0;
  memcpy(ctx->state, is224 ? iv224 : iv256, sizeof(ctx->state));
  ctx->is224 = is224;
  return 0;
}
int mbedtls_sha256_update(mbedtls_sha256_context* ctx, const unsigned char* in, size_t n) {
  size_t fill = ctx->total[0] & 63;
  ctx->total[0] += static_cast<uint32_t>(n);
  if (ctx->total[0] < n) ++ctx->total[1];
  if (fill && n >= 64 - fill) {
    memcpy(ctx->buffer + fill, in, 64 - fill);
    sha256Block(ctx->state, ctx->buffer);
    in += 64 - fill;
    n -= 64 - fill;
    fill = 0;
  }
  for (; n >= 64; in += 64, n -= 64) sha256Block(ctx->state, in);
  if (n) memcpy(ctx->buffer + fill, in, n);
  return 0;
}
int mbedtls_sha256_finish(mbedtls_sha256_context* ctx, unsigned char* out) {
  const uint64_t bits = (static_cast<uint64_t>(ctx->total[1]) << 32 | ctx->total[0]) << 3;
  unsigned char pad[72] = {0x80};
  const size_t used = ctx->total[0] & 63, padLen = used < 56 ? 56 - used : 120 - used;
  unsigned char len[8];
  for (int i = 0; i < 8; ++i) len[i] = static_cast<unsigned char>(bits >> (56 - 8 * i));
  mbedtls_sha256_update(ctx, pad, padLen);
  mbedtls_sha256_update(ctx, len, 8);
  for (int i = 0; i < (ctx->is224 ? 7 : 8); ++i) put32(out + 4 * i, ctx->state[i]);
  return 0;
}
int mbedtls_sha256(const unsigned char* in, size_t n, unsigned char* out, int is224) {
  mbedtls_sha256_context c;
  mbedtls_sha256_init(&c);
  mbedtls_sha256_starts(&c, is224);
  mbedtls_sha256_update(&c, in, n);
  mbedtls_sha256_finish(&c, out);
  return 0;
}

int mbedtls_sha1(const unsigned char* in, size_t n, unsigned char out[20]) {
  uint32_t st[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
  const uint64_t bits = static_cast<uint64_t>(n) << 3;
  size_t i = 0;
  for (; i + 64 <= n; i += 64) sha1Block(st, in + i);
  unsigned char tail[128] = {};
  const size_t rest = n - i;
  memcpy(tail, in + i, rest);
  tail[rest] = 0x80;
  const size_t total = rest < 56 ? 64 : 128;
  for (int k = 0; k < 8; ++k) tail[total - 1 - k] = static_cast<unsigned char>(bits >> (8 * k));
  sha1Block(st, tail);
  if (total == 128) sha1Block(st, tail + 64);
  for (int k = 0; k < 5; ++k) put32(out + 4 * k, st[k]);
  return 0;
}

int mbedtls_base64_encode(unsigned char* dst, size_t dlen, size_t* olen, const unsigned char* src, size_t slen) {
  static const char kAbc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const size_t need = (slen + 2) / 3 * 4 + 1;
  *olen = need;
  if (!dst || dlen < need) return MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL;
  size_t o = 0;
  for (size_t i = 0; i < slen; i += 3) {
    const uint32_t b = static_cast<uint32_t>(src[i]) << 16 | (i + 1 < slen ? src[i + 1] << 8 : 0) |
                       (i + 2 < slen ? src[i + 2] : 0);
    dst[o++] = kAbc[(b >> 18) & 63];
    dst[o++] = kAbc[(b >> 12) & 63];
    dst[o++] = i + 1 < slen ? kAbc[(b >> 6) & 63] : '=';
    dst[o++] = i + 2 < slen ? kAbc[b & 63] : '=';
  }
  dst[o] = 0;
  *olen = o;
  return 0;
}

int mbedtls_base64_decode(unsigned char* dst, size_t dlen, size_t* olen, const unsigned char* src, size_t slen) {
  auto val = [](unsigned char c) -> int {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
  };
  size_t n = 0, pad = 0;
  for (size_t i = 0; i < slen; ++i) {
    const unsigned char c = src[i];
    if (c == '\r' || c == '\n' || c == ' ') continue;
    if (c == '=') {
      ++pad;
      continue;
    }
    if (val(c) < 0 || pad) return MBEDTLS_ERR_BASE64_INVALID_CHARACTER;
    ++n;
  }
  const size_t need = n * 6 / 8;
  *olen = need;
  if (!dst || dlen < need) return MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL;
  uint32_t acc = 0;
  int bitsHeld = 0;
  size_t o = 0;
  for (size_t i = 0; i < slen; ++i) {
    const int v = val(src[i]);
    if (v < 0) continue;
    acc = acc << 6 | static_cast<uint32_t>(v);
    bitsHeld += 6;
    if (bitsHeld >= 8) {
      bitsHeld -= 8;
      dst[o++] = static_cast<unsigned char>(acc >> bitsHeld);
    }
  }
  *olen = o;
  return 0;
}
