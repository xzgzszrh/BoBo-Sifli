// bobo-sifli SF-USERFIX: see sd_volume.h. Every rule below cites the code it reproduces:
//   FatFs = SiFli-SDK rtos/rtthread/components/dfs/filesystems/elmfat/ff.c (R0.14, as built: FF_FS_EXFAT 1,
//           FF_MIN_SS 512, FF_MAX_SS 4096, FF_MULTI_PARTITION 0, FF_LBA64 0)
//   SdFat = greiman/SdFat 2.3.1 src/FatLib/FatPartition.cpp:393, src/ExFatLib/ExFatPartition.cpp:268,
//           src/FsLib/FsVolume.cpp:28 (exFAT tried first, then FAT; part = 1)
#include "sd_volume.h"

#include <cstdio>
#include <cstring>

namespace bobo::sdvol {
namespace {

uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}
uint64_t le64(const uint8_t* p) { return le32(p) | (static_cast<uint64_t>(le32(p + 4)) << 32); }
void st16(uint8_t* p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
}
void st32(uint8_t* p, uint32_t v) {
  for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
bool pow2(uint32_t v) { return v && !(v & (v - 1)); }

// FatFs offsets (ff.c)
constexpr int BS_JmpBoot = 0, BPB_BytsPerSec = 11, BPB_SecPerClus = 13, BPB_RsvdSecCnt = 14, BPB_NumFATs = 16,
              BPB_RootEntCnt = 17, BPB_TotSec16 = 19, BPB_FATSz16 = 22, BPB_TotSec32 = 32, BPB_FATSz32 = 36,
              BPB_FSVer32 = 42, BPB_RootClus32 = 44, BS_FilSysType32 = 82, BS_55AA = 510;
constexpr int BPB_ZeroedEx = 11, BPB_TotSecEx = 72, BPB_FatOfsEx = 80, BPB_FatSzEx = 84, BPB_DataOfsEx = 88,
              BPB_NumClusEx = 92, BPB_RootClusEx = 96, BPB_FSVerEx = 104, BPB_BytsPerSecEx = 108,
              BPB_SecPerClusEx = 109, BPB_NumFATsEx = 110;
constexpr uint32_t MAX_FAT12 = 0xFF5, MAX_FAT16 = 0xFFF5, MAX_FAT32 = 0x0FFFFFF5, MAX_EXFAT = 0x7FFFFFFD;

struct ViewCtx {
  ReadFn rd;
  void* ctx;
  uint32_t base;
};
bool viewRead(void* c, uint32_t lba, uint8_t* s) {
  auto* v = static_cast<ViewCtx*>(c);
  return v->rd(v->ctx, v->base + lba, s);
}

}  // namespace

const char* fsName(Fs f) {
  switch (f) {
    case Fs::Fat12: return "FAT12";
    case Fs::Fat16: return "FAT16";
    case Fs::Fat32: return "FAT32";
    case Fs::ExFat: return "exFAT";
    default: return "none";
  }
}

// ff.c:3711-3746
int ffCheckFs(const uint8_t* s) {
  const uint16_t sign = le16(s + BS_55AA);
  if (sign == 0xAA55 && !memcmp(s + BS_JmpBoot, "\xEB\x76\x90" "EXFAT   ", 11)) return 1;
  uint8_t b = s[BS_JmpBoot];
  if (b == 0xEB || b == 0xE9 || b == 0xE8) {
    if (sign == 0xAA55 && !memcmp(s + BS_FilSysType32, "FAT32   ", 8)) return 0;
    const uint16_t w = le16(s + BPB_BytsPerSec);
    if ((w & (w - 1)) == 0 && w >= 512 && w <= 4096) {
      b = s[BPB_SecPerClus];
      if (b != 0 && (b & (b - 1)) == 0 && (s[BPB_NumFATs] == 1 || s[BPB_NumFATs] == 2) &&
          le16(s + BPB_RootEntCnt) != 0 && le16(s + BPB_FATSz16) != 0)
        return 0;
    }
  }
  return sign == 0xAA55 ? 2 : 3;
}

// ff.c:3881-4003 (SS = 512: the card's sector size, dfs_elm's GET_SECTOR_SIZE)
const char* ffMountReject(const uint8_t* vbr, uint32_t bsect, ReadFn rd, void* ctx) {
  const int fmt = ffCheckFs(vbr);
  if (fmt >= 2) return "not a FAT/exFAT boot sector for FatFs";
  if (fmt == 1) {
    for (int i = BPB_ZeroedEx; i < BPB_ZeroedEx + 53; ++i)
      if (vbr[i]) return "exFAT: BPB_ZeroedEx not zero";
    if (le16(vbr + BPB_FSVerEx) != 0x100) return "exFAT: revision is not 1.00";
    if (vbr[BPB_BytsPerSecEx] != 9) return "exFAT: sector size is not 512";
    const uint64_t maxlba = le64(vbr + BPB_TotSecEx) + bsect;
    if (maxlba >= 0x100000000ull) return "exFAT: beyond 32-bit LBA (FF_LBA64 0)";
    if (vbr[BPB_NumFATsEx] != 1) return "exFAT: 2 FATs (TexFAT)";
    if (vbr[BPB_SecPerClusEx] > 15) return "exFAT: cluster larger than 32768 sectors";  // WORD csize == 0
    const uint32_t csize = 1u << vbr[BPB_SecPerClusEx];
    const uint32_t nclst = le32(vbr + BPB_NumClusEx);
    if (nclst > MAX_EXFAT) return "exFAT: too many clusters";
    const uint32_t nfatent = nclst + 2;
    const uint32_t database = bsect + le32(vbr + BPB_DataOfsEx);
    const uint32_t fatbase = bsect + le32(vbr + BPB_FatOfsEx);
    if (maxlba < static_cast<uint64_t>(database) + static_cast<uint64_t>(nclst) * csize)
      return "exFAT: volume smaller than its clusters";
    const uint32_t dirbase = le32(vbr + BPB_RootClusEx);
    // clst2sect (ff.c): 0 for a cluster number out of range
    const uint32_t dirsect = dirbase - 2 >= nfatent - 2 ? 0 : database + csize * (dirbase - 2);
    uint8_t win[kSector];
    uint32_t so = 0, i = 0;
    for (;;) {
      if (i == 0) {
        if (so >= csize) return "exFAT: no allocation-bitmap entry in the root directory's first cluster";
        if (!rd(ctx, dirsect + so, win)) return "exFAT: I/O error (root directory)";
        ++so;
      }
      if (win[i] == 0x81) break;  // ET_BITMAP
      i = (i + 32) % kSector;
    }
    uint32_t bcl = le32(win + i + 20);
    if (bcl < 2 || bcl >= nfatent) return "exFAT: bad allocation-bitmap cluster";
    for (uint32_t guard = 0;; ++guard) {
      if (guard > nfatent) return "exFAT: allocation-bitmap FAT chain loops";
      if (!rd(ctx, fatbase + bcl / (kSector / 4), win)) return "exFAT: I/O error (FAT)";
      const uint32_t cv = le32(win + bcl % (kSector / 4) * 4);
      if (cv == 0xFFFFFFFF) break;
      if (cv != ++bcl) return "exFAT: allocation bitmap not a contiguous FAT chain";
    }
    return nullptr;
  }
  if (le16(vbr + BPB_BytsPerSec) != kSector) return "FAT: bytes per sector is not 512";
  uint32_t fasize = le16(vbr + BPB_FATSz16);
  if (!fasize) fasize = le32(vbr + BPB_FATSz32);
  const uint32_t fsize = fasize;
  const uint32_t nfats = vbr[BPB_NumFATs];
  if (nfats != 1 && nfats != 2) return "FAT: number of FATs is not 1 or 2";
  fasize *= nfats;
  const uint32_t csize = vbr[BPB_SecPerClus];
  if (!pow2(csize)) return "FAT: sectors per cluster not a power of 2";
  const uint32_t nrootdir = le16(vbr + BPB_RootEntCnt);
  if (nrootdir % (kSector / 32)) return "FAT: root entries not sector aligned";
  uint32_t tsect = le16(vbr + BPB_TotSec16);
  if (!tsect) tsect = le32(vbr + BPB_TotSec32);
  const uint32_t nrsv = le16(vbr + BPB_RsvdSecCnt);
  if (!nrsv) return "FAT: reserved sectors 0";
  const uint32_t sysect = nrsv + fasize + nrootdir / (kSector / 32);
  if (tsect < sysect) return "FAT: volume smaller than its system area";
  const uint32_t nclst = (tsect - sysect) / csize;
  if (!nclst) return "FAT: no clusters";
  int type = 0;
  if (nclst <= MAX_FAT32) type = 32;
  if (nclst <= MAX_FAT16) type = 16;
  if (nclst <= MAX_FAT12) type = 12;
  if (!type) return "FAT: too many clusters";
  uint32_t szbfat;
  const uint32_t nfatent = nclst + 2;
  if (type == 32) {
    if (le16(vbr + BPB_FSVer32) != 0) return "FAT32: BPB_FSVer32 is not 0.0";
    if (nrootdir) return "FAT32: BPB_RootEntCnt is not 0";
    szbfat = nfatent * 4;
  } else {
    if (!nrootdir) return "FAT12/16: BPB_RootEntCnt is 0";
    szbfat = type == 16 ? nfatent * 2 : nfatent * 3 / 2 + (nfatent & 1);
  }
  if (fsize < (szbfat + (kSector - 1)) / kSector) return "FAT: FAT smaller than the clusters need";
  return nullptr;
}

// SdFat 2.3.1 FsVolume::begin -> ExFatPartition::init (ExFatPartition.cpp:296-323), then FatPartition::init
// (FatPartition.cpp:428-503); m_bytesPerSector 512, FAT12_SUPPORT 0.
Fs sdfatVolume(const uint8_t* vbr, const char** why) {
  const char* w = nullptr;
  if (!strncmp(reinterpret_cast<const char*>(vbr) + 3, "EXFAT", 5)) {
    if (vbr[BPB_BytsPerSecEx] == 9) return Fs::ExFat;
    w = "exFAT with sectors other than 512 B";
  }
  // FatPartition::init
  do {
    if (le16(vbr + BPB_BytsPerSec) != kSector) {
      w = w ? w : "bytes per sector is not 512";
      break;
    }
    const uint8_t fatCount = vbr[BPB_NumFATs];
    if (fatCount != 1 && fatCount != 2) {
      w = "number of FATs is not 1 or 2";
      break;
    }
    const uint8_t spc = vbr[BPB_SecPerClus];
    uint8_t shift = 0, tmp = 1;
    bool bad = false;
    for (; spc != tmp; tmp = static_cast<uint8_t>(tmp << 1)) {
      if (tmp == 0) {
        bad = true;
        break;
      }
      ++shift;
    }
    if (bad) {
      w = "sectors per cluster not a power of 2";
      break;
    }
    uint32_t spf = le16(vbr + BPB_FATSz16);
    if (!spf) spf = le32(vbr + BPB_FATSz32);
    const uint32_t rootDirStart = le16(vbr + BPB_RsvdSecCnt) + fatCount * spf;
    const uint32_t dataStart = rootDirStart + (32u * le16(vbr + BPB_RootEntCnt) + kSector - 1) / kSector;
    uint32_t total = le16(vbr + BPB_TotSec16);
    if (!total) total = le32(vbr + BPB_TotSec32);
    const uint32_t clusters = (total - dataStart) >> shift;  // uint32 arithmetic, as SdFat's
    if (clusters < 4085) {
      w = "FAT12 (not built into SdFat)";
      break;
    }
    return clusters < 65525 ? Fs::Fat16 : Fs::Fat32;
  } while (false);
  if (why) *why = w;
  return Fs::None;
}

namespace {

// The patches that make FatFs's detection accept a boot sector SdFat accepts (as `f`).
uint16_t patchesFor(const uint8_t* v, Fs f, uint32_t* totSec) {
  uint16_t p = 0;
  if (le16(v + BS_55AA) != 0xAA55) p |= kPatchSig;
  if (f == Fs::ExFat) {
    if (memcmp(v, "\xEB\x76\x90", 3)) p |= kPatchJump;
    if (memcmp(v + 3, "EXFAT   ", 8)) p |= kPatchExOem;
    for (int i = BPB_ZeroedEx; i < BPB_ZeroedEx + 53; ++i)
      if (v[i]) {
        p |= kPatchExZero;
        break;
      }
    if (le16(v + BPB_FSVerEx) != 0x100) p |= kPatchExVer;
    return p;
  }
  if (v[0] != 0xEB && v[0] != 0xE9 && v[0] != 0xE8) p |= kPatchJump;
  if (f != Fs::Fat32) return static_cast<uint16_t>(p & ~kPatchSig);  // FAT16: check_fs's BPB route needs no 55AA
  if (memcmp(v + BS_FilSysType32, "FAT32   ", 8)) p |= kPatchFat32Str;
  if (le16(v + BPB_FSVer32)) p |= kPatchFsVer;
  // FAT size vs. clusters (ff.c:4003): SdFat never checks; cut the volume to what the FAT indexes.
  uint32_t fsize = le16(v + BPB_FATSz16);
  if (!fsize) fsize = le32(v + BPB_FATSz32);
  const uint32_t nfats = v[BPB_NumFATs], csize = v[BPB_SecPerClus];
  uint32_t tsect = le16(v + BPB_TotSec16);
  if (!tsect) tsect = le32(v + BPB_TotSec32);
  const uint32_t sysect = le16(v + BPB_RsvdSecCnt) + fsize * nfats;
  if (csize && tsect > sysect) {
    const uint32_t nclst = (tsect - sysect) / csize;
    const uint64_t need = (static_cast<uint64_t>(nclst + 2) * 4 + kSector - 1) / kSector;
    if (fsize < need && fsize > 0) {
      const uint64_t maxClusters = static_cast<uint64_t>(fsize) * (kSector / 4) - 2;
      if (maxClusters > MAX_FAT16 && maxClusters <= MAX_FAT32) {
        p |= kPatchTotSec;
        *totSec = static_cast<uint32_t>(sysect + maxClusters * csize);
      }
    }
  }
  return p;
}

void label(Plan& p, const char* what, int n) {
  if (n > 0)
    snprintf(p.source, sizeof(p.source), "%s %d", what, n);
  else
    snprintf(p.source, sizeof(p.source), "%s", what);
}

// One candidate volume at `start` (card-absolute) of `size` sectors: SdFat's rules on its boot sector, then the
// FatFs checks on the patched boot sector as the view will show it. true = take it.
bool tryCandidate(Plan& p, ReadFn rd, void* ctx, uint32_t start, uint32_t size, const char* what, int n,
                  const char** why) {
  uint8_t v[kSector];
  if (!rd(ctx, start, v)) {
    *why = "I/O error reading a boot sector";
    return false;
  }
  const char* w = nullptr;
  const Fs f = sdfatVolume(v, &w);
  if (f == Fs::None) {
    *why = w;
    return false;
  }
  Plan q = p;
  q.totSec = 0;
  q.patches = patchesFor(v, f, &q.totSec);
  patchBootSector(v, q);
  ViewCtx vc{rd, ctx, start};
  const char* r = ffMountReject(v, 0, viewRead, &vc);
  if (r) {
    *why = r;
    return false;
  }
  p.patches = q.patches;
  p.totSec = q.totSec;
  p.fs = f;
  p.start = start;
  p.sectors = size;
  p.mode = Plan::View;
  label(p, what, n);
  return true;
}

}  // namespace

void patchBootSector(uint8_t* s, const Plan& p) {
  const bool ex = p.fs == Fs::ExFat;
  if (p.patches & kPatchJump) {
    s[0] = 0xEB;
    s[1] = ex ? 0x76 : p.fs == Fs::Fat32 ? 0x58 : 0x3C;
    s[2] = 0x90;
  }
  if (p.patches & kPatchSig) {
    s[510] = 0x55;
    s[511] = 0xAA;
  }
  if (p.patches & kPatchFat32Str) memcpy(s + BS_FilSysType32, "FAT32   ", 8);
  if (p.patches & kPatchFsVer) st16(s + BPB_FSVer32, 0);
  if (p.patches & kPatchTotSec) {
    st16(s + BPB_TotSec16, 0);
    st32(s + BPB_TotSec32, p.totSec);
  }
  if (p.patches & kPatchExOem) memcpy(s + 3, "EXFAT   ", 8);
  if (p.patches & kPatchExZero) memset(s + BPB_ZeroedEx, 0, 53);
  if (p.patches & kPatchExVer) st16(s + BPB_FSVerEx, 0x100);
}

Plan plan(ReadFn rd, void* ctx, uint32_t cardSectors) {
  Plan p;
  uint8_t s0[kSector], v[kSector];
  if (!rd(ctx, 0, s0)) {
    p.mode = Plan::IoError;
    p.why = "sector 0 unreadable";
    return p;
  }
  p.sig0 = le16(s0 + BS_55AA) == 0xAA55;
  for (int i = 0; i < 4; ++i) {
    const uint8_t* e = s0 + 446 + 16 * i;
    p.mbr[i] = {e[0], e[4], le32(e + 8), le32(e + 12)};
  }
  p.gpt = p.mbr[0].type == 0xEE;

  // The SDK's FatFs on the raw card (find_volume part 0, ff.c:3752-3803, without FF_LBA64).
  int fmt = ffCheckFs(s0);
  uint32_t bsect = 0;
  const int fmt0 = fmt;
  if (fmt == 2) {
    for (int i = 0; i < 4; ++i) {
      const uint32_t lba = p.mbr[i].start;
      if (!lba) {
        fmt = 3;
      } else if (!rd(ctx, lba, v)) {
        fmt = 4;
      } else {
        fmt = ffCheckFs(v);
      }
      if (fmt <= 1) {
        bsect = lba;
        break;
      }
    }
  }
  p.ffFmt = fmt;
  p.ffStart = bsect;
  if (fmt == 4) {
    p.ffWhy = "I/O error reading a partition boot sector";
  } else if (fmt >= 2) {
    p.ffWhy = fmt0 == 3 ? "sector 0 is no boot sector (no 55AA) and not FAT"
                        : "no boot sector FatFs recognises (sector 0 or MBR entries 1-4)";
  } else {
    if (bsect && !rd(ctx, bsect, v)) {
      p.ffWhy = "I/O error reading the boot sector";
    } else {
      p.ffWhy = ffMountReject(bsect ? v : s0, bsect, rd, ctx);
    }
  }

  // SdFat 2.3.1 on ESP32: MBR entry 1 only (FatPartition.cpp:410-427).
  const Part& e1 = p.mbr[0];
  if (e1.type == 0 || (e1.boot != 0 && e1.boot != 0x80)) {
    p.sdfatWhy = "MBR entry 1 empty or invalid (SdFat reads no superfloppy/other entries)";
  } else if (!rd(ctx, e1.start, v)) {
    p.sdfatWhy = "I/O error reading MBR entry 1's boot sector";
  } else {
    p.sdfatStart = e1.start;
    p.sdfatFs = sdfatVolume(v, &p.sdfatWhy);
  }

  // What BoBo mounts.
  if (!p.ffWhy) {
    p.mode = Plan::Native;
    p.start = bsect;
    p.sectors = bsect ? 0 : cardSectors;
    for (int i = 0; i < 4 && bsect; ++i)
      if (p.mbr[i].start == bsect) {
        p.sectors = p.mbr[i].size;
        label(p, "MBR", i + 1);
      }
    if (!bsect) label(p, "superfloppy", 0);
    const uint8_t* b = bsect ? v : s0;
    if (bsect) rd(ctx, bsect, v);
    p.fs = ffCheckFs(b) == 1 ? Fs::ExFat : sdfatVolume(b, nullptr);
    if (p.fs == Fs::None) p.fs = Fs::Fat12;  // FatFs mounts FAT12, SdFat (FAT12 off) does not
    return p;
  }
  const char* last = p.ffWhy;
  auto sizeOf = [&](uint32_t start, uint32_t sz) {
    if (sz && start < cardSectors && sz <= cardSectors - start) return sz;
    return start < cardSectors ? cardSectors - start : 0u;
  };
  // 1. The volume ESP32 BoBo mounts.
  if (p.sdfatFs != Fs::None && tryCandidate(p, rd, ctx, p.sdfatStart, sizeOf(p.sdfatStart, e1.size), "MBR", 1, &last))
    return p;
  // 2. A lenient scan (SdFat's boot-sector rules): MBR entries 1-4, sector 0, GPT partitions.
  for (int i = 0; i < 4; ++i) {  // (a hybrid GPT disk can carry real MBR entries beside the 0xEE one)
    const Part& e = p.mbr[i];
    if (!e.type || e.type == 0xEE || !e.start || (e.boot != 0 && e.boot != 0x80)) continue;
    if (tryCandidate(p, rd, ctx, e.start, sizeOf(e.start, e.size), "MBR", i + 1, &last)) return p;
  }
  if (tryCandidate(p, rd, ctx, 0, cardSectors, "superfloppy", 0, &last)) return p;
  if (p.gpt && rd(ctx, 1, v) && !memcmp(v, "EFI PART", 8)) {
    const uint64_t ptLba = le64(v + 72);
    const uint32_t n = le32(v + 80), esz = le32(v + 84);
    if (esz == 128 && ptLba < cardSectors) {
      uint8_t t[kSector];
      for (uint32_t i = 0; i < n && i < 128; ++i) {
        if (i % 4 == 0 && !rd(ctx, static_cast<uint32_t>(ptLba) + i / 4, t)) break;
        const uint8_t* e = t + (i % 4) * 128;
        static const uint8_t zero[16] = {};
        if (!memcmp(e, zero, 16)) continue;
        const uint64_t first = le64(e + 32), lastLba = le64(e + 40);
        if (first >= cardSectors || lastLba < first || lastLba >= 0x100000000ull) continue;
        if (tryCandidate(p, rd, ctx, static_cast<uint32_t>(first), sizeOf(static_cast<uint32_t>(first),
                                                                         static_cast<uint32_t>(lastLba - first + 1)),
                         "GPT", static_cast<int>(i + 1), &last))
          return p;
      }
    } else {
      last = "GPT header with an unusual entry size";
    }
  }
  p.mode = Plan::NoFs;
  p.why = last;
  return p;
}

}  // namespace bobo::sdvol
