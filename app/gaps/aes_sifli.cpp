// bobo-sifli SF-GAPS: the mbedTLS AES calls BoBo's CryptoPsa makes (shim/m6/mbedtls/aes.h: init / free / setkey_enc /
// setkey_dec / crypt_cbc; CryptoPsa::aes128CbcDecrypt -> WeReadCrypto, the 微信读书 content key), implemented here
// for the shim's context. Until SF-GAPS compiled WeReadCrypto the shim's functions had no definition at all; a
// generated link stub would have returned 0 ("success") and left the output buffer as it was - so they get a real
// implementation before anything calls them. Portable FIPS-197 AES (128/192/256), byte oriented: no tables beyond the
// two S-boxes (512 B in flash), no allocation. Self-test: FIPS-197 C.1-C.3 and SP 800-38A F.2 (bobo_gaps hash).
#include <mbedtls/aes.h>

#include <cstdio>
#include <cstring>

namespace {
constexpr int kErrInvalidKeyLength = -0x0020;   // MBEDTLS_ERR_AES_INVALID_KEY_LENGTH
constexpr int kErrInvalidInputLength = -0x0022;  // MBEDTLS_ERR_AES_INVALID_INPUT_LENGTH

const uint8_t kSbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76, 0xca, 0x82, 0xc9,
    0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0, 0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f,
    0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15, 0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07,
    0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75, 0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3,
    0x29, 0xe3, 0x2f, 0x84, 0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58,
    0xcf, 0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8, 0x51, 0xa3,
    0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2, 0xcd, 0x0c, 0x13, 0xec, 0x5f,
    0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73, 0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88,
    0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb, 0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac,
    0x62, 0x91, 0x95, 0xe4, 0x79, 0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a,
    0xae, 0x08, 0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a, 0x70,
    0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e, 0xe1, 0xf8, 0x98, 0x11,
    0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf, 0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42,
    0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16};

// The inverse S-box as a constant (flash), not built at run time: static RAM is the board's scarcest resource.
const uint8_t g_inv[256] = {
    0x52, 0x09, 0x6a, 0xd5, 0x30, 0x36, 0xa5, 0x38, 0xbf, 0x40, 0xa3, 0x9e, 0x81, 0xf3, 0xd7, 0xfb, 0x7c, 0xe3, 0x39,
    0x82, 0x9b, 0x2f, 0xff, 0x87, 0x34, 0x8e, 0x43, 0x44, 0xc4, 0xde, 0xe9, 0xcb, 0x54, 0x7b, 0x94, 0x32, 0xa6, 0xc2,
    0x23, 0x3d, 0xee, 0x4c, 0x95, 0x0b, 0x42, 0xfa, 0xc3, 0x4e, 0x08, 0x2e, 0xa1, 0x66, 0x28, 0xd9, 0x24, 0xb2, 0x76,
    0x5b, 0xa2, 0x49, 0x6d, 0x8b, 0xd1, 0x25, 0x72, 0xf8, 0xf6, 0x64, 0x86, 0x68, 0x98, 0x16, 0xd4, 0xa4, 0x5c, 0xcc,
    0x5d, 0x65, 0xb6, 0x92, 0x6c, 0x70, 0x48, 0x50, 0xfd, 0xed, 0xb9, 0xda, 0x5e, 0x15, 0x46, 0x57, 0xa7, 0x8d, 0x9d,
    0x84, 0x90, 0xd8, 0xab, 0x00, 0x8c, 0xbc, 0xd3, 0x0a, 0xf7, 0xe4, 0x58, 0x05, 0xb8, 0xb3, 0x45, 0x06, 0xd0, 0x2c,
    0x1e, 0x8f, 0xca, 0x3f, 0x0f, 0x02, 0xc1, 0xaf, 0xbd, 0x03, 0x01, 0x13, 0x8a, 0x6b, 0x3a, 0x91, 0x11, 0x41, 0x4f,
    0x67, 0xdc, 0xea, 0x97, 0xf2, 0xcf, 0xce, 0xf0, 0xb4, 0xe6, 0x73, 0x96, 0xac, 0x74, 0x22, 0xe7, 0xad, 0x35, 0x85,
    0xe2, 0xf9, 0x37, 0xe8, 0x1c, 0x75, 0xdf, 0x6e, 0x47, 0xf1, 0x1a, 0x71, 0x1d, 0x29, 0xc5, 0x89, 0x6f, 0xb7, 0x62,
    0x0e, 0xaa, 0x18, 0xbe, 0x1b, 0xfc, 0x56, 0x3e, 0x4b, 0xc6, 0xd2, 0x79, 0x20, 0x9a, 0xdb, 0xc0, 0xfe, 0x78, 0xcd,
    0x5a, 0xf4, 0x1f, 0xdd, 0xa8, 0x33, 0x88, 0x07, 0xc7, 0x31, 0xb1, 0x12, 0x10, 0x59, 0x27, 0x80, 0xec, 0x5f, 0x60,
    0x51, 0x7f, 0xa9, 0x19, 0xb5, 0x4a, 0x0d, 0x2d, 0xe5, 0x7a, 0x9f, 0x93, 0xc9, 0x9c, 0xef, 0xa0, 0xe0, 0x3b, 0x4d,
    0xae, 0x2a, 0xf5, 0xb0, 0xc8, 0xeb, 0xbb, 0x3c, 0x83, 0x53, 0x99, 0x61, 0x17, 0x2b, 0x04, 0x7e, 0xba, 0x77, 0xd6,
    0x26, 0xe1, 0x69, 0x14, 0x63, 0x55, 0x21, 0x0c, 0x7d};

inline uint8_t xtime(uint8_t x) { return static_cast<uint8_t>((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }
inline uint8_t mul(uint8_t a, uint8_t b) {
  uint8_t r = 0;
  while (b) {
    if (b & 1) r ^= a;
    a = xtime(a);
    b >>= 1;
  }
  return r;
}

uint8_t* roundKeys(mbedtls_aes_context* ctx) { return reinterpret_cast<uint8_t*>(ctx->buf); }

int expandKey(mbedtls_aes_context* ctx, const unsigned char* key, unsigned int keybits) {
  int nk;
  switch (keybits) {
    case 128: nk = 4; ctx->nr = 10; break;
    case 192: nk = 6; ctx->nr = 12; break;
    case 256: nk = 8; ctx->nr = 14; break;
    default: return kErrInvalidKeyLength;
  }
  ctx->rk_offset = 0;
  uint8_t* w = roundKeys(ctx);  // 4 * (nr + 1) words, at most 240 bytes of the 272
  memcpy(w, key, static_cast<size_t>(nk) * 4);
  uint8_t rcon = 1;
  const int words = 4 * (ctx->nr + 1);
  for (int i = nk; i < words; ++i) {
    uint8_t t[4];
    memcpy(t, w + 4 * (i - 1), 4);
    if (i % nk == 0) {
      const uint8_t first = t[0];
      t[0] = static_cast<uint8_t>(kSbox[t[1]] ^ rcon);
      t[1] = kSbox[t[2]];
      t[2] = kSbox[t[3]];
      t[3] = kSbox[first];
      rcon = xtime(rcon);
    } else if (nk > 6 && i % nk == 4) {
      for (int j = 0; j < 4; ++j) t[j] = kSbox[t[j]];
    }
    for (int j = 0; j < 4; ++j) w[4 * i + j] = static_cast<uint8_t>(w[4 * (i - nk) + j] ^ t[j]);
  }
  return 0;
}

void addRoundKey(uint8_t s[16], const uint8_t* k) {
  for (int i = 0; i < 16; ++i) s[i] ^= k[i];
}

void encryptBlock(const mbedtls_aes_context* ctx, uint8_t s[16]) {
  const uint8_t* w = reinterpret_cast<const uint8_t*>(ctx->buf);
  addRoundKey(s, w);
  for (int round = 1; round <= ctx->nr; ++round) {
    for (int i = 0; i < 16; ++i) s[i] = kSbox[s[i]];
    uint8_t t[16];  // ShiftRows (state is column-major: s[4*c + r])
    for (int c = 0; c < 4; ++c)
      for (int r = 0; r < 4; ++r) t[4 * c + r] = s[4 * ((c + r) & 3) + r];
    if (round != ctx->nr) {
      for (int c = 0; c < 4; ++c) {
        const uint8_t a0 = t[4 * c], a1 = t[4 * c + 1], a2 = t[4 * c + 2], a3 = t[4 * c + 3];
        const uint8_t all = static_cast<uint8_t>(a0 ^ a1 ^ a2 ^ a3);
        t[4 * c] = static_cast<uint8_t>(a0 ^ all ^ xtime(static_cast<uint8_t>(a0 ^ a1)));
        t[4 * c + 1] = static_cast<uint8_t>(a1 ^ all ^ xtime(static_cast<uint8_t>(a1 ^ a2)));
        t[4 * c + 2] = static_cast<uint8_t>(a2 ^ all ^ xtime(static_cast<uint8_t>(a2 ^ a3)));
        t[4 * c + 3] = static_cast<uint8_t>(a3 ^ all ^ xtime(static_cast<uint8_t>(a3 ^ a0)));
      }
    }
    memcpy(s, t, 16);
    addRoundKey(s, w + 16 * round);
  }
}

void decryptBlock(const mbedtls_aes_context* ctx, uint8_t s[16]) {
  const uint8_t* w = reinterpret_cast<const uint8_t*>(ctx->buf);
  addRoundKey(s, w + 16 * ctx->nr);
  for (int round = ctx->nr - 1; round >= 0; --round) {
    uint8_t t[16];  // InvShiftRows
    for (int c = 0; c < 4; ++c)
      for (int r = 0; r < 4; ++r) t[4 * ((c + r) & 3) + r] = s[4 * c + r];
    for (int i = 0; i < 16; ++i) t[i] = g_inv[t[i]];
    addRoundKey(t, w + 16 * round);
    if (round != 0) {
      for (int c = 0; c < 4; ++c) {
        const uint8_t a0 = t[4 * c], a1 = t[4 * c + 1], a2 = t[4 * c + 2], a3 = t[4 * c + 3];
        t[4 * c] = static_cast<uint8_t>(mul(a0, 14) ^ mul(a1, 11) ^ mul(a2, 13) ^ mul(a3, 9));
        t[4 * c + 1] = static_cast<uint8_t>(mul(a0, 9) ^ mul(a1, 14) ^ mul(a2, 11) ^ mul(a3, 13));
        t[4 * c + 2] = static_cast<uint8_t>(mul(a0, 13) ^ mul(a1, 9) ^ mul(a2, 14) ^ mul(a3, 11));
        t[4 * c + 3] = static_cast<uint8_t>(mul(a0, 11) ^ mul(a1, 13) ^ mul(a2, 9) ^ mul(a3, 14));
      }
    }
    memcpy(s, t, 16);
  }
}
}  // namespace

void mbedtls_aes_init(mbedtls_aes_context* ctx) {
  if (ctx) memset(ctx, 0, sizeof(*ctx));
}

void mbedtls_aes_free(mbedtls_aes_context* ctx) {
  if (!ctx) return;
  volatile uint8_t* p = reinterpret_cast<volatile uint8_t*>(ctx);  // the key schedule: wipe it
  for (size_t i = 0; i < sizeof(*ctx); ++i) p[i] = 0;
}

int mbedtls_aes_setkey_enc(mbedtls_aes_context* ctx, const unsigned char* key, unsigned int keybits) {
  return ctx && key ? expandKey(ctx, key, keybits) : kErrInvalidKeyLength;
}

int mbedtls_aes_setkey_dec(mbedtls_aes_context* ctx, const unsigned char* key, unsigned int keybits) {
  return ctx && key ? expandKey(ctx, key, keybits) : kErrInvalidKeyLength;  // the inverse cipher walks it backwards
}

int mbedtls_aes_crypt_cbc(mbedtls_aes_context* ctx, int mode, size_t length, unsigned char iv[16],
                          const unsigned char* input, unsigned char* output) {
  if (!ctx || !iv || (length & 15) || (length && (!input || !output))) return kErrInvalidInputLength;
  if (!ctx->nr) return kErrInvalidKeyLength;
  uint8_t block[16];
  if (mode == MBEDTLS_AES_DECRYPT) {
      for (size_t off = 0; off < length; off += 16) {
      uint8_t next[16];
      memcpy(next, input + off, 16);  // input and output may be the same buffer
      memcpy(block, next, 16);
      decryptBlock(ctx, block);
      for (int i = 0; i < 16; ++i) output[off + i] = static_cast<uint8_t>(block[i] ^ iv[i]);
      memcpy(iv, next, 16);
    }
  } else {
    for (size_t off = 0; off < length; off += 16) {
      for (int i = 0; i < 16; ++i) block[i] = static_cast<uint8_t>(input[off + i] ^ iv[i]);
      encryptBlock(ctx, block);
      memcpy(output + off, block, 16);
      memcpy(iv, block, 16);
    }
  }
  return 0;
}

namespace gaps {
// FIPS-197 Appendix C (ECB, one block each key size) and SP 800-38A F.2.1/F.2.2 (CBC-AES128, 4 blocks).
int aesSelfTest(void (*say)(const char*)) {
  auto hex = [](const char* s, uint8_t* out, size_t n) {
    for (size_t i = 0; i < n; ++i) {
      unsigned v = 0;
      sscanf(s + 2 * i, "%2x", &v);
      out[i] = static_cast<uint8_t>(v);
    }
  };
  int fail = 0;
  char line[64];
  const char* plain = "00112233445566778899aabbccddeeff";
  struct {
    unsigned bits;
    const char* key;
    const char* cipher;
  } ecb[] = {{128, "000102030405060708090a0b0c0d0e0f", "69c4e0d86a7b0430d8cdb78070b4c55a"},
             {192, "000102030405060708090a0b0c0d0e0f1011121314151617", "dda97ca4864cdfe06eaf70a0ec0d7191"},
             {256, "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f",
              "8ea2b7ca516745bfeafc49904b496089"}};
  for (const auto& v : ecb) {
    uint8_t key[32], p[16], c[16], buf[16], iv[16] = {0};
    hex(v.key, key, v.bits / 8);
    hex(plain, p, 16);
    hex(v.cipher, c, 16);
    mbedtls_aes_context ctx;
    mbedtls_aes_init(&ctx);
    mbedtls_aes_setkey_enc(&ctx, key, v.bits);
    mbedtls_aes_crypt_cbc(&ctx, MBEDTLS_AES_ENCRYPT, 16, iv, p, buf);  // zero IV: one CBC block = ECB
    bool ok = memcmp(buf, c, 16) == 0;
    memset(iv, 0, 16);
    mbedtls_aes_setkey_dec(&ctx, key, v.bits);
    mbedtls_aes_crypt_cbc(&ctx, MBEDTLS_AES_DECRYPT, 16, iv, c, buf);
    ok = ok && memcmp(buf, p, 16) == 0;
    mbedtls_aes_free(&ctx);
    fail += ok ? 0 : 1;
    snprintf(line, sizeof(line), "aes-%u fips197 %s", v.bits, ok ? "ok" : "FAIL");
    say(line);
  }
  uint8_t key[16], iv[16], p[64], c[64], buf[64];
  hex("2b7e151628aed2a6abf7158809cf4f3c", key, 16);
  hex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51"
      "30c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710", p, 64);
  hex("7649abac8119b246cee98e9b12e9197d5086cb9b507219ee95db113a917678b2"
      "73bed6b8e3c1743b7116e69e222295163ff1caa1681fac09120eca307586e1a7", c, 64);
  mbedtls_aes_context ctx;
  mbedtls_aes_init(&ctx);
  hex("000102030405060708090a0b0c0d0e0f", iv, 16);
  mbedtls_aes_setkey_enc(&ctx, key, 128);
  mbedtls_aes_crypt_cbc(&ctx, MBEDTLS_AES_ENCRYPT, 64, iv, p, buf);
  bool ok = memcmp(buf, c, 64) == 0;
  hex("000102030405060708090a0b0c0d0e0f", iv, 16);
  mbedtls_aes_setkey_dec(&ctx, key, 128);
  memcpy(buf, c, 64);
  mbedtls_aes_crypt_cbc(&ctx, MBEDTLS_AES_DECRYPT, 64, iv, buf, buf);  // in place, as CryptoPsa may
  ok = ok && memcmp(buf, p, 64) == 0;
  mbedtls_aes_free(&ctx);
  fail += ok ? 0 : 1;
  say(ok ? "aes-128-cbc sp800-38a ok" : "aes-128-cbc sp800-38a FAIL");
  return fail;
}
}  // namespace gaps
