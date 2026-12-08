// bobo-hal SiFli (U-12): the pure parts of the slot write in hal/sifli/ota.cpp, host-tested by
// tools/host/ota/test_ota_src.cpp (no RT-Thread, no SDK).
//
// Why a bounce buffer: rt_flash_write (SiFli SDK drv_spi_flash.c) programs the NOR on MPI2 page by page
// (HAL_QSPIEX_WRITE_PAGE: a DMA from the source buffer into the MPI2 FIFO while MPI2 is in command mode, so the
// slot cannot be read or executed through XIP meanwhile). It copies the source itself - malloc(size), the whole
// length, from the SRAM system heap - when the source is on the same flash or the DMA would cross a 1 MiB boundary;
// with that copy unavailable it returns 0 (a "flash error" in the middle of an update). PSRAM (0x60000000, behind
// MPI1, a different controller than the NOR) is not one of those cases and the DMA can read it, but that path was
// never exercised on this board, a 16 KiB PSRAM block may straddle a 1 MiB boundary (= the SRAM malloc again), and
// with bobo_heap spill on even rt_malloc can hand out PSRAM. So the slot write takes any source and programs from
// internal SRAM only: a source wholly inside HPSYS SRAM goes straight to the driver (as before); anything else is
// copied through one static 256 B (one NOR page) SRAM buffer, one page program per call - no allocation at all,
// so heap fragmentation can no longer fail an update, and callers may keep their 16 KiB chunk in PSRAM.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "bobo_bootsel.h"

namespace bobo::ota::src {

inline constexpr uint32_t kSramBase = 0x20000000u;  // HPSYS SRAM (RAM0..RAM2) on the SF32LB57 HCPU
inline constexpr uint32_t kSramEnd = 0x20080000u;   // (app/gaps/hal_system_sifli.cpp uses the same window)
inline constexpr size_t kNorPage = 256;             // QSPI_NOR_PAGE_SIZE: what one page program writes
inline constexpr size_t kHeadBytes = 8;             // initial SP + reset handler

// The source can be handed to rt_flash_write as it is: wholly inside internal SRAM (never on the NOR, never across
// a 1 MiB DMA boundary - the window is 512 KiB inside the first MiB of 0x2000_0000).
inline bool directSource(uintptr_t p, size_t n) {
  return n > 0 && p >= kSramBase && p < kSramEnd && n <= static_cast<size_t>(kSramEnd - p);
}

// The next bounce step: at most `cap` bytes and never across a NOR page boundary of the destination (one page
// program per driver call, the unit rt_flash_write splits into anyway).
inline size_t bounceStep(uint32_t dst, size_t remaining, size_t cap) {
  const size_t toPage = kNorPage - (dst % kNorPage);
  size_t n = remaining < cap ? remaining : cap;
  return n < toPage ? n : toPage;
}

// Programs len bytes at addr from src through write(addr, ptr, n) -> bytes written: src itself when directSource,
// else page-sized pieces copied into bounce (cap bytes, internal SRAM). False on the first short write.
template <typename Write>
bool program(uint32_t addr, const uint8_t* src, size_t len, uint8_t* bounce, size_t cap, Write&& write,
             bool* bounced = nullptr) {
  if (!len) return true;
  if (directSource(reinterpret_cast<uintptr_t>(src), len)) return write(addr, src, len) == static_cast<int>(len);
  if (bounced) *bounced = true;
  while (len) {
    const size_t n = bounceStep(addr, len, cap);
    memcpy(bounce, src, n);
    if (write(addr, bounce, n) != static_cast<int>(n)) return false;
    addr += static_cast<uint32_t>(n);
    src += n;
    len -= n;
  }
  return true;
}

// The first 8 bytes of an image as they stream in (any chunking, any write offset): the vector table the
// bootloader checks (bobo_slot_vectors_ok: SP in SRAM, Thumb reset handler inside the slot the image is linked at).
struct Head {
  uint8_t b[kHeadBytes] = {};
  uint8_t have = 0;  // bit i: byte i seen

  void reset() { *this = Head{}; }
  void feed(size_t offset, const void* data, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len && offset + i < kHeadBytes; ++i) {
      b[offset + i] = p[i];
      have = static_cast<uint8_t>(have | (1u << (offset + i)));
    }
  }
  bool complete() const { return have == 0xFF; }
  uint32_t word(int i) const {
    uint32_t v;
    memcpy(&v, b + 4 * i, 4);
    return v;
  }
  bool ok() const {
    if (!complete()) return false;
    const uint32_t v[2] = {word(0), word(1)};
    return bobo_slot_vectors_ok(v) != 0;
  }
};

}  // namespace bobo::ota::src
