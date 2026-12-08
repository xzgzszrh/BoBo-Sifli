// bobo-sifli shim (SF-M6): esp_rom_crc32_le = bobo::sys::crc32_le (zlib CRC-32, same values).
#pragma once
#include <bobo/sys.h>
#include <cstdint>
inline uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t* buf, uint32_t len) { return bobo::sys::crc32_le(crc, buf, len); }
