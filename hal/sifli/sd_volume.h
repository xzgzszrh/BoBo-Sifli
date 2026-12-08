// bobo-sifli SF-USERFIX (11-23): which FAT/exFAT volume of a TF card BoBo mounts on SiFli, decided from the card's
// own sectors, read-only. Pure C++ (no RT-Thread): hal/sifli/sd_mount.cpp feeds it the raw block device, the host
// tests (tools/host/sd_volume) feed it synthetic images and run the SDK's own FatFs on the result.
//
// Why: SiFli mounts the card with the SDK's ELM FatFs R0.14 (rtos/rtthread/components/dfs/filesystems/elmfat, ff.c),
// ESP32 BoBo with SdFat 2.3.1 (FsVolume::begin defaults: MBR entry 1). FatFs is stricter in what it recognises as a
// boot sector (check_fs, ff.c:3711: jump byte EB/E9/E8, and for FAT32 the 55AA signature plus the exact string
// "FAT32   " at offset 82; sector 0 itself must carry 55AA) and in the BPB (ff.c:3951-4003: FAT32 version 0.0, FAT
// size >= what the clusters need ...); GPT is compiled out (FF_LBA64 0, ffconf.h:223). A card ESP32 reads can
// therefore be FR_NO_FILESYSTEM (13) on SiFli (the user's card, 11-23 00:30). plan() simulates both readers and,
// when FatFs would refuse a volume SdFat (or a lenient scan of MBR entries 1-4, sector 0 and GPT) accepts, says
// how to present it to FatFs: a block-device view starting at the volume, whose sector 0 is the card's boot sector
// with only the bytes FatFs's detection looks at normalised IN RAM (never written to the card).
#pragma once

#include <cstddef>
#include <cstdint>

namespace bobo::sdvol {

constexpr uint32_t kSector = 512;
// Reads one 512-byte sector at `lba` (card-absolute) into `sector`; false on an I/O error.
using ReadFn = bool (*)(void* ctx, uint32_t lba, uint8_t* sector);

enum class Fs : uint8_t { None, Fat12, Fat16, Fat32, ExFat };
const char* fsName(Fs f);

// The SDK FatFs's check_fs (ff.c:3711) on one sector: 0 FAT VBR, 1 exFAT VBR, 2 a boot sector that is not FAT,
// 3 not a boot sector.
int ffCheckFs(const uint8_t* s);

// The SDK FatFs's mount_volume checks (ff.c:3881-4003) of the volume whose boot sector `vbr` sits at `bsect`
// (exFAT: also the allocation-bitmap entry of the root directory and its FAT chain, read through rd).
// nullptr = FatFs mounts it; otherwise why not.
const char* ffMountReject(const uint8_t* vbr, uint32_t bsect, ReadFn rd, void* ctx);

// SdFat 2.3.1's ExFatPartition::init / FatPartition::init on a boot sector (512-byte sectors, FAT12 off as in
// BoBo's SdFatConfig). Fs::None + *why when it refuses.
Fs sdfatVolume(const uint8_t* vbr, const char** why);

enum Patch : uint16_t {
  kPatchJump = 1 << 0,      // jump instruction -> EB xx 90
  kPatchSig = 1 << 1,       // 55 AA at 510
  kPatchFat32Str = 1 << 2,  // "FAT32   " at 82
  kPatchFsVer = 1 << 3,     // FAT32 BPB_FSVer32 -> 0.0
  kPatchTotSec = 1 << 4,    // FAT32 total sectors cut to what the FAT can index
  kPatchExOem = 1 << 5,     // "EXFAT   " at 3
  kPatchExZero = 1 << 6,    // exFAT BPB_ZeroedEx (11..63) -> 0
  kPatchExVer = 1 << 7,     // exFAT revision -> 1.00
};

struct Part {
  uint8_t boot, type;
  uint32_t start, size;
};

struct Plan {
  enum Mode : uint8_t { Native, View, NoFs, IoError };
  Mode mode = NoFs;
  // sector 0
  bool sig0 = false;  // 55 AA
  Part mbr[4] = {};
  bool gpt = false;   // protective MBR (entry 1 type 0xEE)
  // the SDK's FatFs on the raw card
  int ffFmt = 3;               // find_volume's result (0/1 found, 2/3 none, 4 I/O error)
  uint32_t ffStart = 0;        // the volume it picked
  const char* ffWhy = nullptr; // why its mount fails (nullptr: it mounts)
  // SdFat 2.3.1 (ESP32 BoBo)
  Fs sdfatFs = Fs::None;
  uint32_t sdfatStart = 0;
  const char* sdfatWhy = nullptr;
  // what BoBo mounts
  Fs fs = Fs::None;
  uint32_t start = 0, sectors = 0;  // card-absolute first sector and length of the volume
  uint16_t patches = 0;             // Patch bits applied to the view's sector 0
  uint32_t totSec = 0;              // kPatchTotSec: the total-sector count the view reports
  char source[16] = {};             // "superfloppy", "MBR 1".."MBR 4", "GPT 1".."GPT 128"
  const char* why = nullptr;        // NoFs / IoError: why
};

// Reads sector 0 and the candidate boot sectors (never writes). cardSectors = the card's size in 512-byte sectors.
Plan plan(ReadFn rd, void* ctx, uint32_t cardSectors);

// The view's sector 0: the card's boot sector `s` (512 bytes, modified in place) with plan.patches applied.
void patchBootSector(uint8_t* s, const Plan& p);

}  // namespace bobo::sdvol
