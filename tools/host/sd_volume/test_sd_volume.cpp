// SF-USERFIX host test: hal/sifli/sd_volume.cpp against the SiFli SDK's own FatFs (ff.c R0.14, compiled unchanged
// with the board's DFS ELM options, stubs/rtconfig.h) on synthetic card images - no user data.
// For every case: (1) the SDK FatFs's f_mount on the raw image (what v1214 does); (2) sdvol::plan() (must not change
// a byte of the image); (3) the plan mounted the way the board will mount it - the raw card (Native) or a view at
// the volume with the patched boot sector (View) - and a file written before the mutation read back, a new file
// written and read, the volume's boot sector on the "card" unchanged; (4) NoFs cases stay unmounted.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "ff.h"
#include "diskio.h"
#include "sd_volume.h"

using bobo::sdvol::Plan;

namespace {
constexpr uint32_t kCard = 131072;  // 64 MiB card
std::vector<uint8_t> g_img;
struct Drive {
  uint32_t base = 0, size = kCard;
  bool view = false;
  Plan plan;
} g_drv[2];
int g_fail = 0, g_vbrWrites = 0;

uint8_t* sec(uint32_t lba) { return &g_img[static_cast<size_t>(lba) * 512]; }
void st16(uint8_t* p, uint16_t v) { p[0] = v & 0xff; p[1] = v >> 8; }
void st32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = (v >> (8 * i)) & 0xff; }
void st64(uint8_t* p, uint64_t v) { for (int i = 0; i < 8; ++i) p[i] = (v >> (8 * i)) & 0xff; }
uint64_t fnv(const std::vector<uint8_t>& v) {
  uint64_t h = 1469598103934665603ull;
  for (uint8_t b : v) h = (h ^ b) * 1099511628211ull;
  return h;
}
}  // namespace

extern "C" {
DSTATUS disk_initialize(BYTE) { return 0; }
DSTATUS disk_status(BYTE) { return 0; }
DRESULT disk_read(BYTE pd, BYTE* b, LBA_t s, UINT n) {
  Drive& d = g_drv[pd];
  if (s + n > d.size) return RES_PARERR;
  memcpy(b, sec(d.base + s), n * 512u);
  if (d.view && s == 0) bobo::sdvol::patchBootSector(b, d.plan);  // the board's view does the same (sd_mount.cpp)
  return RES_OK;
}
DRESULT disk_write(BYTE pd, const BYTE* b, LBA_t s, UINT n) {
  Drive& d = g_drv[pd];
  if (s + n > d.size) return RES_PARERR;
  if (d.view && s == 0) {
    ++g_vbrWrites;
    return RES_ERROR;  // the board's view refuses its sector 0
  }
  memcpy(sec(d.base + s), b, n * 512u);
  return RES_OK;
}
DRESULT disk_ioctl(BYTE pd, BYTE cmd, void* buff) {
  switch (cmd) {
    case GET_SECTOR_COUNT: *static_cast<LBA_t*>(buff) = g_drv[pd].size; return RES_OK;
    case GET_SECTOR_SIZE: *static_cast<WORD*>(buff) = 512; return RES_OK;
    case GET_BLOCK_SIZE: *static_cast<DWORD*>(buff) = 1; return RES_OK;
    default: return RES_OK;
  }
}
DWORD get_fattime(void) { return (46u << 25) | (11u << 21) | (23u << 16); }
void* ff_memalloc(UINT n) { return malloc(n); }
void ff_memfree(void* p) { free(p); }
}

namespace {

bool rdImage(void*, uint32_t lba, uint8_t* s) {
  if (lba >= kCard) return false;
  memcpy(s, sec(lba), 512);
  return true;
}

void window(int pd, uint32_t base, uint32_t size) {
  g_drv[pd] = Drive{};
  g_drv[pd].base = base;
  g_drv[pd].size = size;
}

void writeFile(const char* path, const char* text) {
  FIL f;
  UINT bw = 0;
  if (f_open(&f, path, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK || f_write(&f, text, strlen(text), &bw) != FR_OK ||
      f_close(&f) != FR_OK) {
    printf("  setup: write %s failed\n", path);
    exit(2);
  }
}

std::string readFile(const char* path) {
  FIL f;
  char buf[128] = {};
  UINT br = 0;
  if (f_open(&f, path, FA_READ) != FR_OK) return "<open failed>";
  f_read(&f, buf, sizeof(buf) - 1, &br);
  f_close(&f);
  return std::string(buf, br);
}

// A volume made by the SDK FatFs's own f_mkfs (superfloppy inside [start, start+size)), with /BOBO.TXT in it.
void mkvol(uint32_t start, uint32_t size, BYTE fmt, const char* text) {
  window(1, start, size);
  MKFS_PARM opt = {};
  opt.fmt = fmt | FM_SFD;
  opt.n_fat = fmt == FM_EXFAT ? 1 : 2;
  opt.au_size = fmt == FM_FAT32 ? 512 : 0;
  static uint8_t work[4096];
  FRESULT r = f_mkfs("1:", &opt, work, sizeof(work));
  if (r != FR_OK) {
    printf("  setup: f_mkfs %d\n", r);
    exit(2);
  }
  FATFS fs;
  f_mount(&fs, "1:", 1);
  f_mkdir("1:/Books");
  writeFile("1:/BOBO.TXT", text);
  f_unmount("1:");
}

void mbr(int idx, uint8_t type, uint32_t start, uint32_t size, uint8_t boot = 0) {
  uint8_t* e = sec(0) + 446 + 16 * idx;
  e[0] = boot;
  e[4] = type;
  st32(e + 8, start);
  st32(e + 12, size);
  sec(0)[510] = 0x55;
  sec(0)[511] = 0xAA;
}

void fresh() { g_img.assign(static_cast<size_t>(kCard) * 512, 0); }

constexpr uint32_t P = 2048, PS = 100000;  // partition start / size

struct Expect {
  bool native;      // the SDK FatFs mounts the raw card (v1214's behaviour)
  Plan::Mode mode;  // what plan() decides
  bool sdfat;       // SdFat 2.3.1 (ESP32) mounts it (plan's simulation)
};

void run(const char* name, Expect ex, const char* text) {
  const uint64_t h0 = fnv(g_img);
  window(0, 0, kCard);
  FATFS fs;
  const FRESULT native = f_mount(&fs, "0:", 1);
  f_unmount("0:");
  const Plan p = bobo::sdvol::plan(rdImage, nullptr, kCard);
  const bool untouched = fnv(g_img) == h0;
  std::string got = "-";
  bool wrote = true;
  const int vbrWrites0 = g_vbrWrites;
  std::vector<uint8_t> vbr0;
  if (p.mode == Plan::View) vbr0.assign(sec(p.start), sec(p.start) + 512);
  if (p.mode == Plan::Native || p.mode == Plan::View) {
    const char* drv = p.mode == Plan::Native ? "0:" : "1:";
    if (p.mode == Plan::View) {
      window(1, p.start, p.sectors);
      g_drv[1].view = true;
      g_drv[1].plan = p;
    }
    FATFS vfs;
    const FRESULT r = f_mount(&vfs, drv, 1);
    if (r != FR_OK) {
      got = "<mount " + std::to_string(r) + ">";
    } else {
      got = readFile((std::string(drv) + "/BOBO.TXT").c_str());
      FIL f;
      UINT bw = 0;
      wrote = f_open(&f, (std::string(drv) + "/NEW.TXT").c_str(), FA_CREATE_ALWAYS | FA_WRITE) == FR_OK &&
              f_write(&f, "new", 3, &bw) == FR_OK && f_close(&f) == FR_OK &&
              readFile((std::string(drv) + "/NEW.TXT").c_str()) == "new";
      f_unmount(drv);
    }
  }
  const bool vbrKept = vbr0.empty() || !memcmp(vbr0.data(), sec(p.start), 512);
  const bool sdfat = p.sdfatFs != bobo::sdvol::Fs::None;
  const bool readOk = (p.mode == Plan::NoFs || p.mode == Plan::IoError) ? true : got == text && wrote;
  const bool ok = (native == FR_OK) == ex.native && p.mode == ex.mode && sdfat == ex.sdfat && untouched && readOk &&
                  vbrKept && g_vbrWrites == vbrWrites0;
  static const char* modes[] = {"Native", "View", "NoFs", "IoError"};
  printf("%-4s %-44s native f_mount=%-2d plan=%-6s %-11s %-5s @%-6u patches=0x%02x sdfat=%-5s read=%s%s%s\n",
         ok ? "PASS" : "FAIL", name, native, modes[p.mode], p.source, bobo::sdvol::fsName(p.fs), p.start, p.patches,
         bobo::sdvol::fsName(p.sdfatFs), got == text ? "ok" : got.c_str(), untouched ? "" : " IMAGE-CHANGED-BY-PLAN",
         vbrKept ? "" : " VBR-CHANGED");
  if (!ok) {
    ++g_fail;
    printf("     ffWhy=%s sdfatWhy=%s why=%s\n", p.ffWhy ? p.ffWhy : "-", p.sdfatWhy ? p.sdfatWhy : "-",
           p.why ? p.why : "-");
  }
}

}  // namespace

int main() {
  // 1. FAT32 in MBR entry 1 (Windows / SD Formatter layout)
  fresh(); mkvol(P, PS, FM_FAT32, "t1"); mbr(0, 0x0C, P, PS);
  run("FAT32, MBR entry 1", {true, Plan::Native, true}, "t1");
  // 2. FAT32 superfloppy
  fresh(); mkvol(0, kCard, FM_FAT32, "t2");
  run("FAT32 superfloppy (no MBR)", {true, Plan::Native, false}, "t2");
  // 3. FAT32 boot sector without the "FAT32   " string
  fresh(); mkvol(P, PS, FM_FAT32, "t3"); mbr(0, 0x0C, P, PS); memcpy(sec(P) + 82, "FAT     ", 8);
  run("FAT32, no 'FAT32   ' at 82", {false, Plan::View, true}, "t3");
  // 3b. ... padded with NULs
  fresh(); mkvol(P, PS, FM_FAT32, "t3b"); mbr(0, 0x0C, P, PS); memcpy(sec(P) + 82, "FAT32\0\0\0", 8);
  run("FAT32, 'FAT32' NUL-padded at 82", {false, Plan::View, true}, "t3b");
  // 4. FAT32 boot sector without 55AA
  fresh(); mkvol(P, PS, FM_FAT32, "t4"); mbr(0, 0x0C, P, PS); sec(P)[510] = sec(P)[511] = 0;
  run("FAT32, boot sector without 55AA", {false, Plan::View, true}, "t4");
  // 5. FAT32 boot sector with another jump byte
  fresh(); mkvol(P, PS, FM_FAT32, "t5"); mbr(0, 0x0C, P, PS); sec(P)[0] = 0x00; sec(P)[1] = 0x00; sec(P)[2] = 0x00;
  run("FAT32, jump bytes 00 00 00", {false, Plan::View, true}, "t5");
  // 6. FAT32 version 0.1
  fresh(); mkvol(P, PS, FM_FAT32, "t6"); mbr(0, 0x0C, P, PS); st16(sec(P) + 42, 0x0001);
  run("FAT32, BPB_FSVer32 = 0.1", {false, Plan::View, true}, "t6");
  // 7. MBR (sector 0) without 55AA
  fresh(); mkvol(P, PS, FM_FAT32, "t7"); mbr(0, 0x0C, P, PS); sec(0)[510] = sec(0)[511] = 0;
  run("MBR sector 0 without 55AA", {false, Plan::View, true}, "t7");
  // 8. FAT32 in MBR entry 2 (entry 1 empty)
  fresh(); mkvol(P, PS, FM_FAT32, "t8"); mbr(1, 0x0C, P, PS);
  run("FAT32 in MBR entry 2", {true, Plan::Native, false}, "t8");
  // 9. ... and without the FAT32 string
  fresh(); mkvol(P, PS, FM_FAT32, "t9"); mbr(1, 0x0C, P, PS); memcpy(sec(P) + 82, "        ", 8);
  run("FAT32 in MBR entry 2, no FAT32 string", {false, Plan::View, false}, "t9");
  // 10. MBR entry 1 of type 0x07 (exFAT/NTFS id) holding FAT32; type 0x83 (Linux id) holding FAT32
  fresh(); mkvol(P, PS, FM_FAT32, "t10"); mbr(0, 0x07, P, PS);
  run("FAT32 in MBR entry 1 typed 0x07", {true, Plan::Native, true}, "t10");
  fresh(); mkvol(P, PS, FM_FAT32, "t10b"); mbr(0, 0x83, P, PS, 0x80);
  run("FAT32 in MBR entry 1 typed 0x83, boot 0x80", {true, Plan::Native, true}, "t10b");
  // 11. GPT: protective MBR + header + one Microsoft basic data partition with FAT32
  {
    fresh(); mkvol(P, PS, FM_FAT32, "t11"); mbr(0, 0xEE, 1, kCard - 1);
    uint8_t* h = sec(1);
    memcpy(h, "EFI PART", 8); st32(h + 8, 0x00010000); st32(h + 12, 92); st64(h + 24, 1); st64(h + 32, kCard - 1);
    st64(h + 40, 34); st64(h + 48, kCard - 34); st64(h + 72, 2); st32(h + 80, 128); st32(h + 84, 128);
    static const uint8_t basic[16] = {0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
                                      0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7};
    memcpy(sec(2), basic, 16); sec(2)[16] = 1; st64(sec(2) + 32, P); st64(sec(2) + 40, P + PS - 1);
    run("GPT, basic data partition with FAT32", {false, Plan::View, false}, "t11");
  }
  // 12. exFAT in MBR entry 1 (FatFs mkfs)
  fresh(); mkvol(P, PS, FM_EXFAT, "t12"); mbr(0, 0x07, P, PS);
  run("exFAT, MBR entry 1", {true, Plan::Native, true}, "t12");
  // 13. exFAT with a non-zero byte in BPB_ZeroedEx and revision 1.01
  fresh(); mkvol(P, PS, FM_EXFAT, "t13"); mbr(0, 0x07, P, PS); sec(P)[20] = 0x01; st16(sec(P) + 104, 0x0101);
  run("exFAT, BPB_ZeroedEx byte + revision 1.01", {false, Plan::View, true}, "t13");
  // 14. FAT32 whose FAT is too small for its total sectors (TotSec32 grown by 20000)
  fresh(); mkvol(P, PS, FM_FAT32, "t14"); mbr(0, 0x0C, P, PS + 20000);
  st32(sec(P) + 32, PS + 20000);
  run("FAT32, FAT smaller than TotSec32 needs", {false, Plan::View, true}, "t14");
  // 15. blank card / NTFS / random: nothing mounted, nothing written
  fresh();
  run("blank card (all zero)", {false, Plan::NoFs, false}, "");
  fresh(); mbr(0, 0x07, P, PS); memcpy(sec(P), "\xEB\x52\x90NTFS    ", 11); st16(sec(P) + 11, 512); sec(P)[13] = 8;
  sec(P)[510] = 0x55; sec(P)[511] = 0xAA;
  run("NTFS in MBR entry 1", {false, Plan::NoFs, false}, "");
  fresh(); srand(7); for (auto& b : g_img) b = static_cast<uint8_t>(rand());
  run("random bytes", {false, Plan::NoFs, false}, "");
  // 16. MBR entry 1 FAT32 fine but FatFs sees sector 0 as a (stale) FAT32 boot sector first: FatFs native picks
  //     sector 0 -> if that stale volume is broken (FSVer) FatFs fails and BoBo takes ESP32's partition.
  {
    fresh(); mkvol(P, PS, FM_FAT32, "t16");
    uint8_t vbr[512]; memcpy(vbr, sec(P), 512); memcpy(sec(0), vbr, 446);  // stale VBR head in sector 0
    st16(sec(0) + 42, 0x0002); mbr(0, 0x0C, P, PS);
    run("stale FAT32 VBR in sector 0 + MBR entry 1", {false, Plan::View, true}, "t16");
  }
  printf("%s: %d failure(s)\n", g_fail ? "FAILED" : "ALL PASS", g_fail);
  return g_fail ? 1 : 0;
}
