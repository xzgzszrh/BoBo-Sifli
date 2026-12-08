// bobo-hal SiFli backend for <bobo/sys.h>: crc32_le (zlib CRC-32, the values ESP32's esp_rom_crc32_le gives)
// and restart(). random64() stays in sys_log_backend.cpp.
#include <board.h>
#include <rthw.h>
#include <rtthread.h>

#include <bobo/mem.h>
#include <bobo/power.h>
#include <bobo/sys.h>

#include <array>

#include "drv_flash.h"

namespace bobo::sys::sifli {
namespace {

constexpr std::array<uint32_t, 256> makeTable() {
  std::array<uint32_t, 256> t{};
  for (uint32_t i = 0; i < 256; ++i) {
    uint32_t c = i;
    for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    t[i] = c;
  }
  return t;
}
// In flash (.rodata, 1 KiB): GfxRenderer hashes each UI frame (104 KB) once per refresh with it.
constexpr std::array<uint32_t, 256> kTable = makeTable();

}  // namespace

uint32_t crc32(uint32_t crc, const uint8_t* buf, uint32_t len) {
  crc = ~crc;
  // 4 bytes per step where aligned: the frame is word-aligned, so this is the common path.
  while (len && (reinterpret_cast<uintptr_t>(buf) & 3)) {
    crc = kTable[(crc ^ *buf++) & 0xFF] ^ (crc >> 8);
    --len;
  }
  const uint32_t* w = reinterpret_cast<const uint32_t*>(buf);
  for (; len >= 4; len -= 4) {
    crc ^= *w++;
    crc = kTable[crc & 0xFF] ^ (crc >> 8);
    crc = kTable[crc & 0xFF] ^ (crc >> 8);
    crc = kTable[crc & 0xFF] ^ (crc >> 8);
    crc = kTable[crc & 0xFF] ^ (crc >> 8);
  }
  buf = reinterpret_cast<const uint8_t*>(w);
  while (len--) crc = kTable[(crc ^ *buf++) & 0xFF] ^ (crc >> 8);
  return ~crc;
}

uint32_t freeHeap() { return static_cast<uint32_t>(bobo::mem::stats(bobo::mem::Internal).free); }
uint32_t maxAllocHeap() { return static_cast<uint32_t>(bobo::mem::largest_free_block(bobo::mem::Internal)); }

// step 7 part 3b (feature/port 444f5168), SF-INT.
uint32_t psramSize() { return static_cast<uint32_t>(bobo::mem::stats(bobo::mem::Psram).total); }
uint32_t freePsram() { return static_cast<uint32_t>(bobo::mem::stats(bobo::mem::Psram).free); }
uint32_t maxAllocPsram() { return static_cast<uint32_t>(bobo::mem::largest_free_block(bobo::mem::Psram)); }
uint32_t flashSize() {
  // The NOR the code runs from (0x12000000, PY25Q128HA on this board): the driver's handle knows its size.
  const auto* h = static_cast<const FLASH_HandleTypeDef*>(rt_flash_get_handle_by_addr(0x12000000u));
  return h ? static_cast<uint32_t>(h->size) : 0u;
}
// A stable per-chip 48-bit number (interface 444f5168: "efuse_mac = each chip's stable 64-bit id; BoBo derives the
// WeRead device name from it"): the 128-bit chip UID in eFuse bank 0 (bit offset 0, 16 bytes - what the SDK's
// bt_mac_addr_generate_via_uid reads) folded with FNV-1a to 48 bits, locally administered and unicast like a MAC,
// mac[0] in the lowest byte as ESP.getEfuseMac(). Read once. 0 if the UID cannot be read (or is blank).
uint64_t efuseMac() {
  static uint64_t cached = ~0ull;
  if (cached != ~0ull) return cached;
  uint8_t uid[16] = {};
  uint64_t v = 0;
  if (HAL_EFUSE_Read(0, uid, sizeof(uid)) == static_cast<int32_t>(sizeof(uid))) {
    bool blank = true;
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint8_t b : uid) {
      blank = blank && b == 0;
      h = (h ^ b) * 0x100000001b3ull;
    }
    if (!blank) v = ((h & 0xFFFFFFFFFF00ull) | ((h & 0xFCu) | 0x02u)) & 0xFFFFFFFFFFFFull;
  }
  cached = v;
  return v;
}
uint16_t chipRevision() { return static_cast<uint16_t>(__HAL_SYSCFG_GET_REVID()); }

void restart() {
  bobo::power::noteRestart(bobo::power::ResetReason::Software);  // SF-PWR: resetReason() after the reboot
  rt_hw_cpu_reset();
  for (;;) {
  }
}

}  // namespace bobo::sys::sifli
