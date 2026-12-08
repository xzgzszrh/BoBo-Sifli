// bobo-sifli SF-NET (step 8, BoBo's own card update): the SiFli implementation of src/network/FirmwareFlasher.h, the
// interface BoBo's SdFirmwareUpdateActivity (compiled unchanged) calls. The shared FirmwareFlasher.cpp checks an ESP
// image (0xE9 magic, segment table, XOR checksum, chip id at offset 12) - a SiFli slot image is one raw XIP region
// (tools/make_slot_image.py: vector table first, linked at slot A), so this file is to that interface what
// app/net/wifi_sifli.cpp is to WiFi.h. It writes through the same slot-level bobo::ota calls in the same order as
// FirmwareFlasher.cpp (port/ota 83f8ca12): nextPartition, per chunk eraseRaw + writeRaw, switchBoot. On SiFli the raw
// path marks the target INVALID before its first erase, keeps a running CRC-32 of the in-order writes and switchBoot
// records NEW (length + CRC, checked by the bootloader before it starts the slot on trial); BoBo's
// bobo::ota::confirmRunning() at the end of setup() then makes it VALID (hal/sifli/ota.cpp).
// U-12: the chunk is in PSRAM (no 16 KiB SRAM piece needed); a "<image>.crc32" beside the image ("<size> <crc32>",
// written by the build) is enforced when present; the CRC of what was flashed must equal the validated read's before
// switchBoot (BAD_CHECKSUM), and switchBoot itself refuses an image without a slot vector table.
// Wanted in the shared code: an image check behind bobo::ota (or a backend branch in FirmwareFlasher)
// so this file can go; and a SiFli board tag (SiFli builds with FREEINK_DEVICE_METALIO_EINK4PLUS for UI density, so
// its images carry "metalio_eink4plus" - the tag cannot tell the two apart; the vector-table check below does).
#include <Logging.h>
#include <bobo/mem.h>
#include <bobo/ota.h>
#include <bobo/storage.h>
#include <rtthread.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "network/FirmwareBoardTag.h"
#include "network/FirmwareFlasher.h"

namespace firmware_flash {
namespace {

constexpr uint32_t kSlotA = 0x12040000u;      // every slot image is linked here (slot B runs it through the alias)
constexpr uint32_t kSlotSize = 0x7C0000u;     // layout v3 slot
constexpr size_t kMinImage = 64 * 1024;       // vectors + the smallest BoBo image is megabytes; anything this small is not one
constexpr size_t kChunk = 16 * 1024;          // TF read / NOR write unit (4 x kEraseUnit)

bool vectorsOk(const uint8_t* v) {
  uint32_t sp, pc;
  memcpy(&sp, v, 4);
  memcpy(&pc, v + 4, 4);
  return sp >= 0x20000000u && sp <= 0x20100000u && (pc & 1u) && pc >= kSlotA && pc < kSlotA + kSlotSize;
}

uint32_t crc32Update(uint32_t crc, const uint8_t* p, size_t n) {
  crc = ~crc;
  while (n--) {
    crc ^= *p++;
    for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
  }
  return ~crc;
}

// U-12: the 16 KiB chunk in PSRAM (SRAM only as a fallback). After hours of uptime the SRAM heap is too fragmented
// for 16 KiB in one piece (v1939: "no memory for the 16384 B buffer"); bobo::ota::writeRaw programs the NOR from
// internal SRAM whatever the source (hal/sifli/ota.cpp programSlot), so the chunk may be anywhere.
uint8_t* chunkAlloc() {
  return static_cast<uint8_t*>(bobo::mem::alloc_prefer(kChunk, bobo::mem::Psram, bobo::mem::Internal));
}

// U-12: a card image carries no checksum of its own, so the two reads of the file must agree: validateImageFile
// keeps (path, size, CRC-32) of the pass that checked it; flashFromSdPath compares the CRC of what it wrote before
// switchBoot records the slot NEW (a card read error, or the file replaced in between, is refused, BAD_CHECKSUM).
struct Validated {
  char path[192] = {};
  size_t size = 0;
  uint32_t crc = 0;
  bool set = false;
};
Validated g_validated;

// U-12: the build writes "<size> <crc32 hex>" next to every image (project-ab/out/app-vN.bin.crc32). When that file
// is on the card beside the image, the image must match it (size: BAD_SIZE, CRC: BAD_CHECKSUM) - a truncated or
// damaged copy is refused before anything is erased. No sidecar: as before (vector table, size, board tag; the two
// reads must agree; the bootloader's CRC and trial boot remain).
bool readSidecar(const char* sdPath, size_t* size, uint32_t* crc) {
  char side[200];
  if (snprintf(side, sizeof(side), "%s.crc32", sdPath) >= static_cast<int>(sizeof(side))) return false;
  if (!bobo::storage::exists(side)) return false;
  char text[40] = {};
  const size_t n = bobo::storage::readFileToBuffer(side, text, sizeof(text) - 1);
  if (!n || n >= sizeof(text)) return false;
  text[n] = 0;
  char* end = nullptr;
  const unsigned long s = strtoul(text, &end, 10);
  if (!end || *end != ' ') return false;
  char* end2 = nullptr;
  const unsigned long c = strtoul(end + 1, &end2, 16);
  if (end2 == end + 1) return false;
  *size = s;
  *crc = static_cast<uint32_t>(c);
  return true;
}

}  // namespace

Result validateImageFile(const char* sdPath, size_t partitionSize) {
  bobo::storage::File f;
  if (!bobo::storage::openFileForRead("FW", sdPath, f) || !f) return Result::OPEN_FAIL;
  const size_t size = f.fileSize();
  if (size < kMinImage) return Result::TOO_SMALL;
  if (size > kSlotSize || (partitionSize && size > partitionSize)) return Result::TOO_LARGE;
  g_validated.set = false;
  size_t sideSize = 0;
  uint32_t sideCrc = 0;
  const bool hasSide = readSidecar(sdPath, &sideSize, &sideCrc);
  if (hasSide && sideSize != size) {
    LOG_ERR("FW", "%s: %u B, its .crc32 says %u B (truncated copy?)", sdPath, static_cast<unsigned>(size),
            static_cast<unsigned>(sideSize));
    return Result::BAD_SIZE;
  }
  auto* buf = chunkAlloc();
  if (!buf) return Result::OOM;
  board_tag::Scanner tag;
  uint32_t crc = 0;
  size_t got = 0;
  Result r = Result::OK;
  while (got < size) {
    const int n = f.read(buf, kChunk);
    if (n <= 0) {
      r = Result::READ_FAIL;
      break;
    }
    if (got == 0 && (n < 8 || !vectorsOk(buf))) {
      // An ESP image (0xE9...) or anything else: not a slot image for this device.
      LOG_ERR("FW", "%s: not a SiFli slot image (first bytes %02x %02x %02x %02x)", sdPath, buf[0], buf[1], buf[2], buf[3]);
      r = Result::BAD_MAGIC;
      break;
    }
    tag.feed(buf, static_cast<size_t>(n));
    crc = crc32Update(crc, buf, static_cast<size_t>(n));
    got += static_cast<size_t>(n);
  }
  bobo::mem::free(buf);
  if (r == Result::OK && tag.mismatch()) {
    LOG_ERR("FW", "%s: image is tagged for board '%s'", sdPath, tag.foundName());
    r = Result::WRONG_BOARD;
  }
  if (r == Result::OK && hasSide && crc != sideCrc) {
    LOG_ERR("FW", "%s: crc32 %08lx, its .crc32 says %08lx", sdPath, static_cast<unsigned long>(crc),
            static_cast<unsigned long>(sideCrc));
    r = Result::BAD_CHECKSUM;
  }
  if (r == Result::OK) {
    f.seek(0);
    snprintf(g_validated.path, sizeof(g_validated.path), "%s", sdPath);
    g_validated.size = got;
    g_validated.crc = crc;
    g_validated.set = strlen(sdPath) < sizeof(g_validated.path);
  }
  LOG_INF("FW", "validate %s: %s, %u B, crc32 %08lx%s", sdPath, resultName(r), static_cast<unsigned>(got),
          static_cast<unsigned long>(crc), hasSide ? " (checked against .crc32)" : " (no .crc32 beside it)");
  return r;
}

Result flashFromSdPath(const char* sdPath, ProgressCb onProgress, void* ctx, bool alreadyValidated) {
  namespace ota = bobo::ota;
  const ota::Partition* dest = ota::nextPartition();
  if (!dest) return Result::NO_PARTITION;
  if (!alreadyValidated) {
    const Result v = validateImageFile(sdPath, dest->size);
    if (v != Result::OK) return v;
  }
  bobo::storage::File f;
  if (!bobo::storage::openFileForRead("FW", sdPath, f) || !f) return Result::OPEN_FAIL;
  const size_t total = f.fileSize();
  if (total > dest->size) return Result::TOO_LARGE;
  if (total < kMinImage) return Result::TOO_SMALL;
  // The validated pass must be this file at this size (TOCTOU: card swapped, file replaced or truncated since).
  if (!g_validated.set || strcmp(g_validated.path, sdPath) != 0 || g_validated.size != total) {
    LOG_ERR("FW", "%s: %u B is not the file validateImageFile checked: refused", sdPath, static_cast<unsigned>(total));
    return Result::BAD_SIZE;
  }
  const uint32_t wantCrc = g_validated.crc;
  auto* buf = chunkAlloc();
  if (!buf) return Result::OOM;
  const uint32_t t0 = rt_tick_get_millisecond();
  size_t pos = 0;
  uint32_t crc = 0;
  Result r = Result::OK;
  while (pos < total) {
    const int n = f.read(buf, kChunk);
    if (n <= 0) {
      r = Result::READ_FAIL;
      break;
    }
    if (pos == 0 && (n < 8 || !vectorsOk(buf))) {  // TOCTOU: the card may have changed since the check
      r = Result::BAD_MAGIC;
      break;
    }
    const size_t eraseLen = (static_cast<size_t>(n) + ota::kEraseUnit - 1) / ota::kEraseUnit * ota::kEraseUnit;
    if (ota::eraseRaw(dest, pos, eraseLen) != ota::kOk) {
      r = Result::ERASE_FAIL;
      break;
    }
    if (ota::writeRaw(dest, pos, buf, static_cast<size_t>(n)) != ota::kOk) {
      r = Result::WRITE_FAIL;
      break;
    }
    crc = crc32Update(crc, buf, static_cast<size_t>(n));
    pos += static_cast<size_t>(n);
    if (onProgress) onProgress(pos, total, ctx);
  }
  bobo::mem::free(buf);
  if (r == Result::OK && pos != total) r = Result::READ_FAIL;
  if (r == Result::OK && crc != wantCrc) {
    // Before switchBoot: the slot stays INVALID (eraseRaw recorded it), the running slot stays the boot slot.
    LOG_ERR("FW", "%s: crc32 %08lx written, %08lx validated: refused", sdPath, static_cast<unsigned long>(crc),
            static_cast<unsigned long>(wantCrc));
    r = Result::BAD_CHECKSUM;
  }
  if (r == Result::OK && !ota::switchBoot(dest)) r = Result::OTADATA_FAIL;
  LOG_INF("FW", "flash %s -> %s @%08lx: %s, %u of %u B in %lu ms", sdPath, dest->label,
          static_cast<unsigned long>(dest->address), resultName(r), static_cast<unsigned>(pos),
          static_cast<unsigned>(total), static_cast<unsigned long>(rt_tick_get_millisecond() - t0));
  return r;
}

const char* resultName(Result r) {
  switch (r) {
    case Result::OK: return "OK";
    case Result::OPEN_FAIL: return "OPEN_FAIL";
    case Result::TOO_SMALL: return "TOO_SMALL";
    case Result::TOO_LARGE: return "TOO_LARGE";
    case Result::BAD_MAGIC: return "BAD_MAGIC";
    case Result::BAD_SEGMENTS: return "BAD_SEGMENTS";
    case Result::BAD_CHECKSUM: return "BAD_CHECKSUM";
    case Result::BAD_SHA: return "BAD_SHA";
    case Result::BAD_CHIP: return "BAD_CHIP";
    case Result::WRONG_BOARD: return "WRONG_BOARD";
    case Result::BAD_SIZE: return "BAD_SIZE";
    case Result::NO_PARTITION: return "NO_PARTITION";
    case Result::OOM: return "OOM";
    case Result::READ_FAIL: return "READ_FAIL";
    case Result::ERASE_FAIL: return "ERASE_FAIL";
    case Result::WRITE_FAIL: return "WRITE_FAIL";
    case Result::OTADATA_FAIL: return "OTADATA_FAIL";
  }
  return "?";
}

// No ESP chip id on SiFli: the running slot's reset vector stands in (both slots run images linked at slot A).
uint16_t runningPartitionChipId() {
  uint8_t v[8] = {};
  if (bobo::ota::readRaw(bobo::ota::runningPartition(), 0, v, sizeof(v)) != bobo::ota::kOk) return 0xFFFF;
  return vectorsOk(v) ? static_cast<uint16_t>(0x0057) : static_cast<uint16_t>(0xFFFF);  // SF32LB57
}

}  // namespace firmware_flash
