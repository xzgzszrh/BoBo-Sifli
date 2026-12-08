// U-12 host test: hal/sifli/ota_src.h - the slot write's flash-source rule (SRAM directly, anything else through a
// 256 B SRAM page buffer, no allocation), the page-bounded bounce steps and the streamed vector-table check that
// Update::verify / switchBoot apply before a slot is recorded NEW.
//   wsl -d Ubuntu -- sh .../tools/host/ota/run.sh
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "ota_src.h"

namespace src = bobo::ota::src;

namespace {
int g_fail = 0;
#define CHECK(c)                                                  \
  do {                                                            \
    if (!(c)) {                                                   \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);    \
      ++g_fail;                                                   \
    }                                                             \
  } while (0)

constexpr uint32_t kBase = BOBO_SLOT_B_ADDR;

struct FakeNor {
  std::vector<uint8_t> mem = std::vector<uint8_t>(64 * 1024, 0xFF);
  int calls = 0, failAt = -1;
  size_t maxLen = 0;
  bool crossedPage = false;
  const uint8_t* lastSrc = nullptr;
  int write(uint32_t addr, const uint8_t* p, size_t n) {
    ++calls;
    lastSrc = p;
    if (calls == failAt) return 0;  // rt_flash_write's "copy failed" / program error
    if (n > maxLen) maxLen = n;
    if ((addr % src::kNorPage) + n > src::kNorPage) crossedPage = true;
    for (size_t i = 0; i < n; ++i) mem[addr - kBase + i] &= p[i];  // NOR: program only clears bits
    return static_cast<int>(n);
  }
};

void testDirectSource() {
  CHECK(src::directSource(0x20000000u, 16));
  CHECK(src::directSource(0x20027000u, 16384));
  CHECK(src::directSource(0x2007FF00u, 256));
  CHECK(!src::directSource(0x2007FF00u, 257));        // runs past the SRAM window
  CHECK(!src::directSource(0x20080000u, 1));
  CHECK(!src::directSource(0x1FFFFFFFu, 4));
  CHECK(!src::directSource(0x60000000u, 16384));      // PSRAM (MPI1)
  CHECK(!src::directSource(0x600FE000u, 16384));      // PSRAM across a 1 MiB DMA boundary
  CHECK(!src::directSource(0x12040000u, 256));        // the NOR itself (XIP)
  CHECK(!src::directSource(0x10000000u, 256));        // MPI1 window
  CHECK(!src::directSource(0x20000000u, 0));
}

void testBounceStep() {
  CHECK(src::bounceStep(kBase, 16384, 256) == 256);
  CHECK(src::bounceStep(kBase + 0x10, 16384, 256) == 256 - 0x10);
  CHECK(src::bounceStep(kBase + 0xFF, 16384, 256) == 1);
  CHECK(src::bounceStep(kBase, 100, 256) == 100);
  CHECK(src::bounceStep(kBase + 200, 100, 256) == 56);
  CHECK(src::bounceStep(kBase, 16384, 64) == 64);
}

void testProgram(uint32_t off, size_t len) {
  FakeNor nor;
  std::vector<uint8_t> data(len);
  for (size_t i = 0; i < len; ++i) data[i] = static_cast<uint8_t>(i * 131u + off + 7u);
  alignas(32) uint8_t page[src::kNorPage];
  bool bounced = false;
  const bool ok = src::program(
      kBase + off, data.data(), len, page, sizeof(page),
      [&](uint32_t a, const uint8_t* p, size_t n) { return nor.write(a, p, n); }, &bounced);
  CHECK(ok);
  CHECK(bounced);  // a host pointer is never in 0x2000_0000..: every write went through the page buffer
  CHECK(nor.lastSrc == page);
  CHECK(nor.maxLen <= src::kNorPage);
  CHECK(!nor.crossedPage);
  CHECK(std::memcmp(&nor.mem[off], data.data(), len) == 0);
  CHECK(nor.mem[off + len] == 0xFF);
  if (off) CHECK(nor.mem[off - 1] == 0xFF);
  const size_t pages = (off % 256 + len + 255) / 256;
  CHECK(nor.calls == static_cast<int>(pages));
}

void testProgramFailure() {
  FakeNor nor;
  nor.failAt = 3;
  std::vector<uint8_t> data(16384, 0x5A);
  uint8_t page[src::kNorPage];
  const bool ok = src::program(kBase, data.data(), data.size(), page, sizeof(page),
                               [&](uint32_t a, const uint8_t* p, size_t n) { return nor.write(a, p, n); });
  CHECK(!ok);
  CHECK(nor.calls == 3);  // stops at the first short write
  CHECK(src::program(kBase, data.data(), 0, page, sizeof(page),
                     [&](uint32_t, const uint8_t*, size_t) { return -1; }));  // nothing to do
}

void put32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4); }

void testHead() {
  uint8_t img[32] = {};
  put32(img, 0x20027A00u);      // initial SP in SRAM
  put32(img + 4, 0x12045C41u);  // Thumb reset handler inside slot A (every slot image is linked there)
  for (size_t chunk = 1; chunk <= 9; ++chunk) {
    src::Head h;
    for (size_t off = 0; off < sizeof(img); off += chunk) {
      CHECK(!h.ok() || off >= 8);
      h.feed(off, img + off, chunk < sizeof(img) - off ? chunk : sizeof(img) - off);
    }
    CHECK(h.complete());
    CHECK(h.ok());
  }
  {  // out of order (raw writes) and bytes beyond the head ignored
    src::Head h;
    h.feed(4, img + 4, 28);
    CHECK(!h.complete() && !h.ok());
    h.feed(0, img, 4);
    CHECK(h.ok());
  }
  auto bad = [&](uint32_t sp, uint32_t pc) {
    uint8_t b[8];
    put32(b, sp);
    put32(b + 4, pc);
    src::Head h;
    h.feed(0, b, 8);
    return !h.ok();
  };
  CHECK(bad(0x20027A00u, 0x12045C40u));               // not Thumb
  CHECK(bad(0x20027A02u, 0x12045C41u));               // SP not word aligned
  CHECK(bad(0x60000000u, 0x12045C41u));               // SP in PSRAM
  CHECK(bad(0x20027A00u, 0x12800041u));               // linked at slot B
  CHECK(bad(0x20027A00u, BOBO_SLOT_A_ADDR + BOBO_SLOT_SIZE + 1u));
  CHECK(bad(0x000008E9u, 0x40080400u));               // an ESP image (0xE9 magic)
  CHECK(bad(0xFFFFFFFFu, 0xFFFFFFFFu));               // erased / empty
  CHECK(!bad(0x20100000u, BOBO_SLOT_A_ADDR + 1u));    // the bootloader's bounds, inclusive SP top
  src::Head none;
  CHECK(!none.ok());
}
}  // namespace

int main() {
  testDirectSource();
  testBounceStep();
  for (uint32_t off : {0u, 1u, 0x10u, 0xFFu, 0x100u, 0x1003u})
    for (size_t len : {size_t{1}, size_t{8}, size_t{255}, size_t{256}, size_t{257}, size_t{4096}, size_t{16384},
                       size_t{16383}})
      testProgram(off, len);
  testProgramFailure();
  testHead();
  std::printf("%s (%d failures)\n", g_fail ? "FAIL" : "PASS", g_fail);
  return g_fail ? 1 : 0;
}
