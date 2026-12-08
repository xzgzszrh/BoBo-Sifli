// bobo-hal SiFli backend for <bobo/sys.h> (feature/port 8da523ce interface; SF-M6).
//   crc32_le  zlib's CRC-32 (the values esp_rom_crc32_le gives on ESP32), table-driven, hal/sifli/sys_backend.cpp
//   restart   rt_hw_cpu_reset() (HAL_PMU_Reboot): an ordinary reset, the A/B bootloader picks the slot again
// SiFli extra (proposed in M2, not in the interface yet):
//   random64  TRNG mixed with the microsecond clock (splitmix64)
#pragma once

#include <cstddef>
#include <cstdint>

namespace bobo::sys {

namespace sifli {
uint32_t crc32(uint32_t crc, const uint8_t* buf, uint32_t len);
[[noreturn]] void restart();
}  // namespace sifli

BOBO_INLINE uint32_t crc32_le(uint32_t crc, const uint8_t* buf, uint32_t len) { return sifli::crc32(crc, buf, len); }
BOBO_INLINE void restart() { sifli::restart(); }
// feature/port 897f43f7: the SRAM heap behind new/malloc for small blocks (= ESP.getFreeHeap/getMaxAllocHeap).
namespace sifli {
uint32_t freeHeap();
uint32_t maxAllocHeap();
}  // namespace sifli
BOBO_INLINE uint32_t free_heap() { return sifli::freeHeap(); }
BOBO_INLINE uint32_t max_alloc_heap() { return sifli::maxAllocHeap(); }
// feature/port 444f5168 (step 7 part 3b; SF-INT): the rest of ESP.*, Arduino's types. hal/sifli/sys_backend.cpp.
//   psram_size / free_psram / max_alloc_psram  the PSRAM heap (bobo::mem Psram; = the shim's ESP.getPsram*)
//   flash_size       the NOR chip (PY25Q128HA, 16 MiB) from the flash driver
//   efuse_mac        a stable per-chip 48-bit number from the eFuse chip UID (sys_backend.cpp),
//                    MAC-shaped like ESP.getEfuseMac() (mac[0] in the lowest byte)
//   chip_model       "SF32LB57";  chip_revision  the HPSYS revision id (__HAL_SYSCFG_GET_REVID)
namespace sifli {
uint32_t psramSize();
uint32_t freePsram();
uint32_t maxAllocPsram();
uint32_t flashSize();
uint64_t efuseMac();
uint16_t chipRevision();
}  // namespace sifli
BOBO_INLINE uint32_t psram_size() { return sifli::psramSize(); }
BOBO_INLINE uint32_t free_psram() { return sifli::freePsram(); }
BOBO_INLINE uint32_t max_alloc_psram() { return sifli::maxAllocPsram(); }
BOBO_INLINE uint32_t flash_size() { return sifli::flashSize(); }
BOBO_INLINE uint64_t efuse_mac() { return sifli::efuseMac(); }
BOBO_INLINE const char* chip_model() { return "SF32LB57"; }
BOBO_INLINE uint16_t chip_revision() { return sifli::chipRevision(); }

uint64_t random64();

}  // namespace bobo::sys
