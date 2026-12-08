// SF-M3 A/B test glue (CONFIG_BOBO_AB_LAYOUT only): healthy-start confirmation,
// the deliberately crashing test variant, and console commands
//   bobo_ab [status]            record + running slot
//   bobo_ab ota <tf path> [crc32] [noreboot]   update the inactive slot from a TF-card file, then reboot; refused
//                               before anything is written: not 64 KiB..slot size, no slot vector table; with crc32
//                               (8 hex) a mismatch is refused before the slot is recorded NEW; without it the
//                               build's <path>.crc32 ("<size> <crc32>") is used when it is on the card
//   bobo_ab valid | rollback | reboot
//   bobo_ab stress <n>          rewrite the boot-select record n times (power-cut tests)
//   bobo_ab clean               remove /bobo-m3-test from the TF card
//   bobo_rx <path> <size>       receive a file over the console into /bobo-m3-test (tools/m3_push.py)
#include <rtconfig.h>

#ifdef BOBO_AB_LAYOUT

#include <board.h>
#include <finsh.h>
#include <rtdevice.h>
#include <rthw.h>
#include <rtthread.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

#include <bobo/mem.h>

#include "bobo/display.h"
#include "sifli_hal.h"
#include "bobo/fs.h"
#include "bobo/os.h"
#include <bobo/ota.h>
#include <bobo/power.h>
#include "bobo_bootsel.h"

#ifndef BOBO_TEST_VERSION
#define BOBO_TEST_VERSION 1
#endif
#ifndef BOBO_TEST_CRASH
#define BOBO_TEST_CRASH 0
#endif

extern "C" int bobo_ota_stress(int n, int quiet);  // hal/sifli/ota.cpp
extern "C" void bobo_ota_diag(void);
extern "C" int bobo_ota_erase_inactive(int passes, int unit);

namespace {

struct MemFree {
  void operator()(void* p) const { bobo::mem::free(p); }
};

constexpr const char* kTestRoot = "/bobo-m3-test";

void printStatus(const char* why) {
  const auto s = bobo::ota::status();
  rt_kprintf(
      "BOBO-AB: %s: v%d running=%c next=%c A=%s(%lu B) B=%s(%lu B) seq=%lu rollbacks=%lu%s%s%s\n", why,
      BOBO_TEST_VERSION, 'A' + static_cast<int>(s.running), 'A' + static_cast<int>(s.next),
      bobo::ota::stateName(s.state[0]), static_cast<unsigned long>(s.length[0]), bobo::ota::stateName(s.state[1]),
      static_cast<unsigned long>(s.length[1]), static_cast<unsigned long>(s.seq), static_cast<unsigned long>(s.rollbacks),
      s.rolledBack ? " ROLLED-BACK" : "", s.badImage ? " BAD-IMAGE" : "", s.hasRecord ? "" : " (no record yet)");
}

bool underTestRoot(const char* p) {
  const size_t n = strlen(kTestRoot);
  return p && !strncmp(p, kTestRoot, n) && p[n] == '/' && !strstr(p, "..");
}

// expectCrc: the image's CRC-32 (tools/make_slot_image.py / the build's app-vN.bin.crc32), checked against what was
// written BEFORE the slot is recorded NEW; hasCrc false = no expectation (the read-back check still runs).
int otaFromFile(const char* path, bool rebootAfter, bool hasCrc, uint32_t expectCrc) {
  using namespace bobo;
  // T0 for the whole update: no LIGHT sleep and the HCPU stays at 240 MHz. Lowering the run mode re-clocks SDMMC2
  // with no check for a transfer in flight (sd_mount.cpp); with 超省电模式 on, the minute clock's redraw boosts and
  // then lowers it, and v1972's OTA stopped for good at 2 MB in the TF read right after such a re-clock (12-04).
  const power::Constraint fullSpeed("ota");
  fs::File f;
  if (!f.open(fs::Volume::Sd, path, fs::Read)) {
    rt_kprintf("BOBO-AB: ota: cannot open %s\n", path);
    return -1;
  }
  const int64_t size = f.size();
  if (!hasCrc) {
    // The build's "<size> <crc32>" sidecar (project-ab/out/app-vN.bin.crc32) when it was copied beside the image.
    fs::File side;
    std::string sp = std::string(path) + ".crc32";
    char text[40] = {};
    if (side.open(fs::Volume::Sd, sp.c_str(), fs::Read)) {
      const int n = side.read(reinterpret_cast<uint8_t*>(text), sizeof(text) - 1);
      char* end = nullptr;
      const unsigned long s = n > 0 ? strtoul(text, &end, 10) : 0;
      char* end2 = nullptr;
      const unsigned long c = end && *end == ' ' ? strtoul(end + 1, &end2, 16) : 0;
      if (end2 && end2 != end + 1) {
        if (static_cast<int64_t>(s) != size) {
          rt_kprintf("BOBO-AB: ota: %s is %ld B, %s says %lu B (truncated copy?): refused\n", path,
                     static_cast<long>(size), sp.c_str(), s);
          return -1;
        }
        hasCrc = true;
        expectCrc = static_cast<uint32_t>(c);
        rt_kprintf("BOBO-AB: ota: expecting crc32 %08lx from %s\n", static_cast<unsigned long>(expectCrc), sp.c_str());
      }
    }
  }
  // U-12: nothing below touches the record until the file looks like a slot image (size, vector table) and the
  // buffer exists - a refused or failed start leaves the other slot as it was.
  constexpr int64_t kMinImage = 64 * 1024;
  if (size < kMinImage || size > static_cast<int64_t>(BOBO_SLOT_SIZE)) {
    rt_kprintf("BOBO-AB: ota: %s is %ld B: %s (slot %lu B): refused\n", path, static_cast<long>(size),
               size < kMinImage ? "too small for an image" : "image too big",
               static_cast<unsigned long>(BOBO_SLOT_SIZE));
    return -1;
  }
  // U-12 (v1939, 3 h up: "no memory for the 16384 B buffer", SRAM fragmented): the chunk lives in PSRAM (SRAM only
  // if PSRAM has no 16 KiB piece). The slot write programs the NOR from internal SRAM whatever the source
  // (hal/sifli/ota.cpp programSlot, a static page buffer), so this buffer may be anywhere.
  constexpr size_t kBuf = 16384;
  const std::unique_ptr<uint8_t, MemFree> hold(
      static_cast<uint8_t*>(bobo::mem::alloc_prefer(kBuf, bobo::mem::Psram, bobo::mem::Internal)));
  uint8_t* const buf = hold.get();
  if (!buf) {
    rt_kprintf("BOBO-AB: ota: no memory for the %u B buffer (PSRAM or SRAM)\n", static_cast<unsigned>(kBuf));
    return -1;
  }
  uint64_t readUs = 0;
  const uint64_t t0 = os::now_us();
  int n = f.read(buf, kBuf);
  readUs += os::now_us() - t0;
  {
    uint32_t v[2] = {0, 0};
    if (n >= 8) memcpy(v, buf, sizeof(v));
    if (n < 8 || !bobo_slot_vectors_ok(v)) {
      rt_kprintf("BOBO-AB: ota: %s is not a SiFli slot image (sp %08lx pc %08lx): refused, nothing written\n", path,
                 static_cast<unsigned long>(v[0]), static_cast<unsigned long>(v[1]));
      return -1;
    }
  }
  ota::Update u;
  ota::Error e = u.begin(static_cast<uint32_t>(size));
  rt_kprintf("BOBO-AB: ota begin %s %ld B -> slot %c: %s (buffer %s)\n", path, static_cast<long>(size),
             'A' + static_cast<int>(u.target()), ota::errorName(e),
             reinterpret_cast<uintptr_t>(buf) >= 0x60000000u ? "PSRAM" : "SRAM");
  if (e != ota::kOk) return -1;
  uint32_t nextReport = 1u << 20;
  for (bool first = true; u.written() < size; first = false) {
    if (!first) {
      const uint64_t r0 = os::now_us();
      n = f.read(buf, kBuf);
      readUs += os::now_us() - r0;
    }
    if (n <= 0) {
      rt_kprintf("BOBO-AB: ota: read error / file shorter than %ld B at %lu: slot stays INVALID\n",
                 static_cast<long>(size), static_cast<unsigned long>(u.written()));
      u.abort();
      return -1;
    }
    e = u.write(buf, static_cast<size_t>(n));
    if (e != ota::kOk) {
      rt_kprintf("BOBO-AB: ota write at %lu: %s\n", static_cast<unsigned long>(u.written()), ota::errorName(e));
      u.abort();
      return -1;
    }
    if (u.written() >= nextReport) {
      rt_kprintf("BOBO-AB: ota %lu/%ld B %lu ms\n", static_cast<unsigned long>(u.written()), static_cast<long>(size),
                 static_cast<unsigned long>((os::now_us() - t0) / 1000));
      nextReport += 1u << 20;
    }
  }
  // finish() in its two halves: the expected checksum is compared between them, so a mismatch never reaches the
  // record (the target stays INVALID, the running slot stays the boot slot).
  e = u.verify();
  if (e == ota::kOk && hasCrc && u.crc32() != expectCrc) {
    rt_kprintf("BOBO-AB: ota: checksum mismatch: image crc32 %08lx, expected %08lx: refused, slot stays INVALID\n",
               static_cast<unsigned long>(u.crc32()), static_cast<unsigned long>(expectCrc));
    u.abort();
    return -1;
  }
  if (e == ota::kOk) {
    if (hasCrc) rt_kprintf("BOBO-AB: ota: crc32 %08lx matches\n", static_cast<unsigned long>(expectCrc));
    e = u.commit();
  }
  const uint64_t total = os::now_us() - t0;
  const double mb = static_cast<double>(size) / 1048576.0;
  char line[200];
  snprintf(line, sizeof(line),
           "BOBO-AB: ota finish: %s; %ld B in %.2f s = %.3f MB/s (erase %.2f s, program %.2f s, tf read %.2f s, "
           "verify %.2f s, records %.3f s)\n",
           ota::errorName(e), static_cast<long>(size), total / 1e6, mb / (total / 1e6), u.eraseUs / 1e6,
           u.programUs / 1e6, readUs / 1e6, u.verifyUs / 1e6, u.recordUs / 1e6);
  rt_kprintf("%s", line);
  if (e != ota::kOk) return -1;
  printStatus("after ota");
  if (rebootAfter) ota::reboot();
  return 0;
}

// --- bobo_rx: file transfer over the console (4 KiB chunks + CRC-32, ack per chunk) ---
bool readExact(rt_device_t dev, uint8_t* p, size_t n, uint32_t timeoutMs) {
  size_t got = 0;
  const uint32_t t0 = bobo::os::now_ms();
  while (got < n) {
    const rt_size_t k = rt_device_read(dev, 0, p + got, n - got);
    if (k > 0) {
      got += k;
      continue;
    }
    if (bobo::os::now_ms() - t0 > timeoutMs) return false;
    rt_thread_mdelay(1);
  }
  return true;
}

void drain(rt_device_t dev) {
  uint8_t tmp[64];
  const uint32_t t0 = bobo::os::now_ms();
  while (bobo::os::now_ms() - t0 < 50)
    if (rt_device_read(dev, 0, tmp, sizeof(tmp)) == 0) rt_thread_mdelay(5);
}

void bobo_rx(int argc, char** argv) {
  using namespace bobo;
  if (argc != 3 || !underTestRoot(argv[1])) {
    rt_kprintf("usage: bobo_rx %s/<file> <size>\n", kTestRoot);
    return;
  }
  const uint32_t size = static_cast<uint32_t>(strtoul(argv[2], nullptr, 10));
  std::string path = argv[1];
  const std::string dir = path.substr(0, path.rfind('/'));
  if (!fs::makeDirs(fs::Volume::Sd, dir.c_str())) {
    rt_kprintf("BOBO_RX FAIL mkdir %s\n", dir.c_str());
    return;
  }
  const std::string part = path + ".part";
  fs::File f;
  if (!f.open(fs::Volume::Sd, part.c_str(), fs::Write)) {
    rt_kprintf("BOBO_RX FAIL open\n");
    return;
  }
  rt_device_t con = rt_console_get_device();
  // SF-NET: heap, not static RAM0; U-12: PSRAM first (see otaFromFile), it only goes to the card.
  const std::unique_ptr<uint8_t, MemFree> hold(
      static_cast<uint8_t*>(bobo::mem::alloc_prefer(4096 + 4, bobo::mem::Psram, bobo::mem::Internal)));
  uint8_t* const buf = hold.get();
  if (!buf) {
    rt_kprintf("BOBO_RX FAIL no memory\n");
    return;
  }
  uint32_t total = 0, crcAll = 0, retries = 0;
  const uint64_t t0 = os::now_us();
  drain(con);
  rt_kprintf("BOBO_RX READY %lu\n", static_cast<unsigned long>(size));
  while (total < size) {
    const uint32_t n = size - total > 4096 ? 4096 : size - total;
    if (!readExact(con, buf, n + 4, 5000)) {
      rt_kprintf("BOBO_RX FAIL timeout at %lu\n", static_cast<unsigned long>(total));
      return;
    }
    uint32_t want;
    memcpy(&want, buf + n, 4);
    if (bobo_crc32_update(0, buf, n) != want) {
      drain(con);
      ++retries;
      rt_kprintf("R\n");
      continue;
    }
    if (f.write(buf, n) != static_cast<int>(n)) {
      rt_kprintf("BOBO_RX FAIL write\n");
      return;
    }
    crcAll = bobo_crc32_update(crcAll, buf, n);
    total += n;
    rt_kprintf("K\n");
  }
  if (!f.close() || !fs::replace(fs::Volume::Sd, part.c_str(), path.c_str())) {
    rt_kprintf("BOBO_RX FAIL close\n");
    return;
  }
  rt_kprintf("BOBO_RX DONE %lu %08lx retries=%lu %lu ms\n", static_cast<unsigned long>(total),
             static_cast<unsigned long>(crcAll), static_cast<unsigned long>(retries),
             static_cast<unsigned long>((os::now_us() - t0) / 1000));
}
MSH_CMD_EXPORT(bobo_rx, receive a file over the console into /bobo-m3-test);

void bobo_ab(int argc, char** argv) {
  using namespace bobo;
  const char* sub = argc > 1 ? argv[1] : "status";
  if (!strcmp(sub, "status")) {
    printStatus("status");
  } else if (!strcmp(sub, "ota") && argc >= 3) {
    // bobo_ab ota <path> [crc32] [noreboot]  (crc32: 8 hex digits, optional 0x; either order)
    bool reboot = true, hasCrc = false, bad = false;
    uint32_t crc = 0;
    for (int i = 3; i < argc; ++i) {
      if (!strcmp(argv[i], "noreboot")) {
        reboot = false;
        continue;
      }
      const char* h = argv[i];
      if (h[0] == '0' && (h[1] == 'x' || h[1] == 'X')) h += 2;
      char* end = nullptr;
      const unsigned long v = strtoul(h, &end, 16);
      if (strlen(h) == 8 && end && !*end) {
        hasCrc = true;
        crc = static_cast<uint32_t>(v);
      } else {
        rt_kprintf("BOBO-AB: ota: unknown argument '%s' (crc32 = 8 hex digits, or noreboot)\n", argv[i]);
        bad = true;
      }
    }
    if (!bad) otaFromFile(argv[2], reboot, hasCrc, crc);
  } else if (!strcmp(sub, "valid")) {
    rt_kprintf("BOBO-AB: markValid: %s\n", ota::errorName(ota::confirmRunning()));
    printStatus("status");
  } else if (!strcmp(sub, "rollback")) {
    rt_kprintf("BOBO-AB: rollback: %s\n", ota::errorName(ota::rollback()));
    printStatus("status");
  } else if (!strcmp(sub, "reboot")) {
    ota::reboot();
  } else if (!strcmp(sub, "stress") && argc >= 3) {
    const int mode = argc > 3 ? (!strcmp(argv[3], "quiet") ? 1 : !strcmp(argv[3], "erase") ? 2 : 0) : 0;
    rt_kprintf("BOBO-AB: stress end: %d\n", bobo_ota_stress(atoi(argv[2]), mode));
  } else if (!strcmp(sub, "diag")) {
    bobo_ota_diag();
  } else if (!strcmp(sub, "erase")) {
    // bobo_ab erase [passes] [sector]: 64 KiB blocks by default, 4 KiB sectors with "sector".
    rt_kprintf("BOBO-AB: erase end: %d\n", bobo_ota_erase_inactive(argc > 2 ? atoi(argv[2]) : 1,
                                                                  argc > 3 && !strcmp(argv[3], "sector") ? 4 : 64));
  } else if (!strcmp(sub, "wdt") && argc >= 5) {
    // Watchdog probe: bobo_ab wdt <1|i> <seconds> <response 0|1> [hang]
    WDT_HandleTypeDef h;
    memset(&h, 0, sizeof(h));
    h.Instance = argv[2][0] == 'i' ? hwp_iwdt : hwp_wdt1;
    const uint32_t sec = static_cast<uint32_t>(atoi(argv[3]));
    h.Init.Reload = 32768u * sec;
    h.Init.Reload2 = 32768u;
    auto* w = static_cast<WDT_TypeDef*>(h.Instance);
    rt_kprintf("BOBO-AB: wdt %s before: CR=%08lx SR=%08lx\n", argv[2], static_cast<unsigned long>(w->WDT_CR),
               static_cast<unsigned long>(w->WDT_SR));
    __HAL_WDT_INT(&h, atoi(argv[4]));
    HAL_WDT_Init(&h);
    const uint32_t s0 = w->WDT_SR;
    rt_thread_mdelay(500);
    const uint32_t s1 = w->WDT_SR;
    const uint32_t c0 = (s0 & WDT_WDT_SR_WDT_CNT_Msk) >> WDT_WDT_SR_WDT_CNT_Pos;
    const uint32_t c1 = (s1 & WDT_WDT_SR_WDT_CNT_Msk) >> WDT_WDT_SR_WDT_CNT_Pos;
    rt_kprintf("BOBO-AB: wdt %s started: CR=%08lx SR0=%08lx SR1=%08lx cnt %lu -> %lu in 500 ms (%ld Hz)\n", argv[2],
               static_cast<unsigned long>(w->WDT_CR), static_cast<unsigned long>(s0), static_cast<unsigned long>(s1),
               static_cast<unsigned long>(c0), static_cast<unsigned long>(c1),
               static_cast<long>(2 * (static_cast<long>(c0) - static_cast<long>(c1))));
    if (argc > 5 && !strcmp(argv[5], "hang")) {
      rt_kprintf("BOBO-AB: wdt: hanging with interrupts off at %lu ms\n", static_cast<unsigned long>(os::now_ms()));
      rt_thread_mdelay(20);
      rt_hw_interrupt_disable();
      for (;;) {
      }
    }
  } else if (!strcmp(sub, "wdtstop") && argc >= 3) {
    WDT_HandleTypeDef h;
    memset(&h, 0, sizeof(h));
    h.Instance = argv[2][0] == 'i' ? hwp_iwdt : hwp_wdt1;
    __HAL_WDT_STOP(&h);
    rt_kprintf("BOBO-AB: wdt %s stopped, SR=%08lx\n", argv[2],
               static_cast<unsigned long>(static_cast<WDT_TypeDef*>(h.Instance)->WDT_SR));
  } else if (!strcmp(sub, "clean")) {
    const bool ok = !fs::exists(fs::Volume::Sd, kTestRoot) || fs::removeTree(fs::Volume::Sd, kTestRoot);
    rt_kprintf("BOBO-AB: clean %s: %s, still there: %s\n", kTestRoot, ok ? "ok" : "FAILED",
               fs::exists(fs::Volume::Sd, kTestRoot) ? "yes" : "no");
  } else {
    rt_kprintf("usage: bobo_ab [status|ota <path> [crc32] [noreboot]|valid|rollback|reboot|stress <n>|clean]\n");
  }
}
MSH_CMD_EXPORT(bobo_ab, A/B update test commands);

// SF-M4: the panel frame (Gray4, what the last submit showed) as hex over the console, for a
// host-side picture of the screen (tools/m4_fbgrab.py). ~8 s at 1 Mbaud.
void bobo_fb(int, char**) {
  // What the glass shows, always as the portrait picture tools/m4_fbgrab.py expects (684 x 1216, 4 bpp, 342 B
  // rows). SF-M6: both frames are in the panel's native orientation (1216 x 684): portrait (x, y) = native
  // row 683 - x, column y.
  namespace d = bobo::display;
  const d::FrameInfo g4 = d::sifli::peek(d::Format::Gray4);
  const d::FrameInfo m1 = d::sifli::peek(d::Format::Mono1);
  const bool mono = d::sifli::shownFormat() == d::Format::Mono1;
  const int width = g4.height, height = g4.width, stride = (width + 1) / 2;  // portrait
  rt_device_t con = rt_console_get_device();
  rt_kprintf("BOBO_FB BEGIN %d %d %d%s\n", width, height, stride, mono ? " mono1" : "");
  static char line[2 * 400 + 8];
  static uint8_t conv[400];
  static const char kHex[] = "0123456789abcdef";
  uint32_t crc = 0;
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; x += 2) {
      uint8_t v = 0;
      for (int k = 0; k < 2 && x + k < width; ++k) {
        const int r = width - 1 - (x + k);
        uint8_t level;
        if (mono) {
          level = ((m1.pixels[r * m1.stride + y / 8] >> (7 - (y & 7))) & 1) ? 15 : 0;
        } else {
          const uint8_t b = g4.pixels[r * g4.stride + y / 2];
          level = (y & 1) ? static_cast<uint8_t>(b >> 4) : static_cast<uint8_t>(b & 15u);
        }
        v |= static_cast<uint8_t>(level << (4 * k));
      }
      conv[x / 2] = v;
    }
    int n = 0;
    line[n++] = 'F';
    line[n++] = ' ';
    for (int i = 0; i < stride; ++i) {
      line[n++] = kHex[conv[i] >> 4];
      line[n++] = kHex[conv[i] & 15];
    }
    line[n++] = '\n';
    rt_device_write(con, 0, line, n);
    crc = bobo_crc32_update(crc, conv, stride);
  }
  rt_kprintf("BOBO_FB END %08lx\n", static_cast<unsigned long>(crc));
}
MSH_CMD_EXPORT(bobo_fb, dump the panel frame as hex);

}  // namespace

// main(): before anything else.
extern "C" void bobo_ab_boot_report(void) {
  printStatus("boot");
  bobo_ota_diag();
#if BOBO_TEST_CRASH
  rt_kprintf("BOBO-AB: v%d is the deliberately crashing test build: faulting now\n", BOBO_TEST_VERSION);
  rt_thread_mdelay(200);
  __builtin_trap();
#endif
}

// The shell, after the first screen is on the panel and the TF card is mounted.
extern "C" void bobo_ab_healthy(void) {
  const bobo::ota::Error e = bobo::ota::confirmRunning();
  rt_kprintf("BOBO-AB: healthy start, markValid: %s\n", bobo::ota::errorName(e));
  printStatus("confirmed");
}

extern "C" int bobo_test_version(void) { return BOBO_TEST_VERSION; }

#endif  // BOBO_AB_LAYOUT

// SF-M5: frames per waveform mode of the panel BIN in the image (28 C table) - which fast modes exist.
// The vendor reader keeps one table loaded; only while the panel is idle (the next refresh reloads it).
extern "C" {
#include "epd_panel_stats.h"
#include "epd_waveform_bin_reader.h"
}
void bobo_wave(int, char**) {
  if (!epd_panel_idle()) {
    rt_kprintf("BOBO_WAVE panel busy, try again\n");
    return;
  }
  static const char* const kNames[] = {"GC16", "DU", "-", "INIT", "GL16_FAST", "GL16", "A2", "DU4"};
  for (int m = 0; m < 8; ++m)
    rt_kprintf("BOBO_WAVE mode=%d %s frames=%lu\n", m, kNames[m],
               static_cast<unsigned long>(waveform_bin_reader_get_frames(28, static_cast<WAVE_TABLE_MODE_T>(m))));
}
MSH_CMD_EXPORT(bobo_wave, frames per waveform mode of the panel BIN);
// SF-M5: bobo::storage (feature/port step 4 interface, SiFli DFS backend) on the TF card.
//   bobo_st [path]     list a folder / read the first bytes of a file (read-only)
//   bobo_st selftest   write, read back, rename, replace, remove inside /bobo-m3-test/st (then removed)
#include "bobo/storage.h"
void bobo_st(int argc, char** argv) {
  namespace st = bobo::storage;
  const char* path = argc > 1 ? argv[1] : "/";
  rt_kprintf("BOBO_ST ready=%d free_kib=%lu sectors=%lu changes=%lu\n", st::ready() ? 1 : 0,
             static_cast<unsigned long>(st::freeBytes() / 1024u), static_cast<unsigned long>(st::cardSectors()),
             static_cast<unsigned long>(st::changeCount()));
  if (!strcmp(path, "selftest")) {
    const char* dir = "/bobo-m3-test/st";
    static const char kText[] = "bobo::storage SiFli selftest\n";
    bool ok = st::mkdir(dir, true);
    {
      st::File f;
      ok = ok && st::openFileForWrite("ST", "/bobo-m3-test/st/a.txt", f) && f.write(kText, sizeof(kText) - 1) == sizeof(kText) - 1;
      ok = f.close() && ok;
    }
    std::string back;
    ok = ok && st::readFileToString("ST", std::string("/bobo-m3-test/st/a.txt"), 256, back) && back == kText;
    ok = ok && st::rename("/bobo-m3-test/st/a.txt", "/bobo-m3-test/st/b.txt") && !st::exists("/bobo-m3-test/st/a.txt");
    {
      st::File f = st::open("/bobo-m3-test/st/c.tmp", O_WRONLY | O_CREAT | O_TRUNC);
      ok = ok && f && f.write(reinterpret_cast<const uint8_t*>("x"), 1) == 1;
      f.close();
    }
    ok = ok && !st::rename("/bobo-m3-test/st/c.tmp", "/bobo-m3-test/st/b.txt");  // rename never replaces
    ok = ok && st::replaceFile("/bobo-m3-test/st/c.tmp", "/bobo-m3-test/st/b.txt");
    char small[8] = {};
    ok = ok && st::readFileToBuffer("/bobo-m3-test/st/b.txt", small, sizeof(small)) == 1 && small[0] == 'x';
    ok = ok && st::removeDir(dir) && !st::exists(dir);
    rt_kprintf("BOBO_ST selftest %s, changes=%lu, %s still there: %s\n", ok ? "PASS" : "FAIL",
               static_cast<unsigned long>(st::changeCount()), dir, st::exists(dir) ? "yes" : "no");
    return;
  }
  st::File d = st::open(path);
  if (!d) {
    rt_kprintf("BOBO_ST cannot open %s\n", path);
    return;
  }
  if (d.isDirectory()) {
    int n = 0;
    for (st::File f = d.openNextFile(); f && n < 40; f = d.openNextFile(), ++n) {
      char name[64];
      f.getName(name, sizeof(name));
      rt_kprintf("BOBO_ST  %s%s %lu\n", name, f.isDirectory() ? "/" : "", static_cast<unsigned long>(f.fileSize64()));
    }
    rt_kprintf("BOBO_ST %s: %d entries\n", path, n);
  } else {
    char buf[33];
    const int r = d.read(buf, 32);
    buf[r > 0 ? r : 0] = 0;
    rt_kprintf("BOBO_ST %s: %lu B, read %d B\n", path, static_cast<unsigned long>(d.fileSize64()), r);
  }
}
MSH_CMD_EXPORT(bobo_st, bobo::storage test: list a folder / read a file / selftest);