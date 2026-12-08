// bobo-hal SiFli backend for <bobo/ota.h> (SF-M3): the otadata record of the
// patched second-stage bootloader (bootloader/include/bobo_bootsel.h,
// bootloader/board/bobo_ab.c). Only in the A/B build (CONFIG_BOBO_AB_LAYOUT).
#include <rtconfig.h>

#ifdef BOBO_AB_LAYOUT

#include <board.h>
#include <rtdevice.h>
#include <rthw.h>
#include <rtthread.h>

#include <cstdio>
#include <cstring>

#include <bobo/ota.h>
#include "bobo/os.h"
#include "bobo_bootsel.h"
#include "drv_flash.h"
#include "ota_src.h"

namespace bobo::ota {
namespace {

constexpr uint32_t kBlock = 0x10000;  // erase unit while writing a slot

struct Record {
  bobo_bootsel_t r;
  int newest = -1;  // sector holding it, -1 = none (factory default)
};

Record readRecord() {
  Record out;
  bobo_bootsel_t s[2];
  // otadata is outside the slot alias window: a plain XIP read is the physical sector.
  SCB_InvalidateDCache_by_Addr(reinterpret_cast<void*>(BOBO_BOOTSEL_ADDR), 2 * BOBO_BOOTSEL_SECTOR);
  memcpy(&s[0], reinterpret_cast<const void*>(BOBO_BOOTSEL_ADDR), sizeof(s[0]));
  memcpy(&s[1], reinterpret_cast<const void*>(BOBO_BOOTSEL_ADDR + BOBO_BOOTSEL_SECTOR), sizeof(s[1]));
  out.newest = bobo_bootsel_pick(&s[0], &s[1], &out.r);
  if (out.newest < 0) bobo_bootsel_default(&out.r);
  return out;
}

// Same rule as the bootloader: never touch the sector with the newest record.
bool writeRecord(Record& rec, uint64_t* us = nullptr) {
  const uint64_t t0 = os::now_us();
  const int target = rec.newest < 0 ? 0 : 1 - rec.newest;
  const uint32_t addr = BOBO_BOOTSEL_ADDR + static_cast<uint32_t>(target) * BOBO_BOOTSEL_SECTOR;
  rec.r.seq += 1;
  rec.r.crc32 = bobo_bootsel_crc(&rec.r);
  alignas(4) static bobo_bootsel_t buf;  // SRAM source for the flash driver
  buf = rec.r;
  bool ok = rt_flash_erase(addr, BOBO_BOOTSEL_SECTOR) == RT_EOK;
  if (ok) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(addr);
    for (size_t i = 0; i < sizeof(buf); ++i) ok = ok && p[i] == 0xFF;
  }
  ok = ok && rt_flash_write(addr, reinterpret_cast<const uint8_t*>(&buf), sizeof(buf)) == static_cast<int>(sizeof(buf));
  ok = ok && memcmp(reinterpret_cast<const void*>(addr), &buf, sizeof(buf)) == 0;
  const uint64_t dt = os::now_us() - t0;
  if (us) *us += dt;
  rt_kprintf("BOBO-AB: app write seq=%lu boot=%c st=%s/%s sector=%d %s %lu us\n", static_cast<unsigned long>(rec.r.seq),
             'A' + rec.r.boot, bobo_state_name(rec.r.state[0]), bobo_state_name(rec.r.state[1]), target,
             ok ? "ok" : "FAILED", static_cast<unsigned long>(dt));
  if (ok) rec.newest = target;
  return ok;
}

Slot runningSlot() {
  // The bootloader leaves the MPI2 alias offset at 0 for slot A and at B - A for slot B.
  return hwp_mpi2->AAOAR ? Slot::B : Slot::A;
}

uint32_t slotAddr(Slot s) { return bobo_slot_addr(static_cast<int>(s)); }
Slot other(Slot s) { return s == Slot::A ? Slot::B : Slot::A; }

// The bootloader starts IWDT for a Pending image (bootloader/board/bobo_ab.c).
void stopTrialWatchdog() {
  if (hwp_iwdt->WDT_SR & WDT_WDT_SR_WDT_ACTIVE) {
    WDT_HandleTypeDef w;
    memset(&w, 0, sizeof(w));
    w.Instance = hwp_iwdt;
    __HAL_WDT_STOP(&w);
    rt_kprintf("BOBO-AB: trial watchdog stopped\n");
  }
}

// Is a write aimed at slot A really landing in slot A while we run from B
// (command-mode program vs. the XIP alias)? Program a pattern into A's last
// sector and make sure B's last sector (physical, not aliased) did not change.
bool aliasProbe() {
  const uint32_t off = BOBO_SLOT_SIZE - 0x1000;
  const uint32_t a = BOBO_SLOT_A_ADDR + off, b = BOBO_SLOT_B_ADDR + off;
  const uint8_t* pb = reinterpret_cast<const uint8_t*>(b);
  SCB_InvalidateDCache_by_Addr(reinterpret_cast<void*>(b), 0x1000);
  for (uint32_t i = 0; i < 64; ++i)
    if (pb[i] != 0xFF) {
      rt_kprintf("BOBO-AB: alias probe skipped (slot B tail in use)\n");
      return true;
    }
  alignas(4) static const char kPat[16] = "BOBO-ALIAS-PRB!";
  alignas(4) static char pat[16];
  memcpy(pat, kPat, sizeof(pat));
  if (rt_flash_erase(a, 0x1000) != RT_EOK ||
      rt_flash_write(a, reinterpret_cast<const uint8_t*>(pat), sizeof(pat)) != static_cast<int>(sizeof(pat)))
    return false;
  SCB_InvalidateDCache_by_Addr(reinterpret_cast<void*>(b), 0x1000);
  const bool hitB = memcmp(pb, pat, sizeof(pat)) == 0;
  rt_kprintf("BOBO-AB: alias probe: program of A+%#lx %s\n", static_cast<unsigned long>(off),
             hitB ? "LANDED IN B (aborting)" : "stayed in A (B unchanged)");
  if (hitB) rt_flash_erase(b, 0x1000);  // it was blank before
  rt_flash_erase(a, 0x1000);
  return !hitB;
}

rt_mutex* lock() {
  static rt_mutex m;
  static bool init = false;
  if (!init) {
    rt_base_t l = rt_hw_interrupt_disable();
    if (!init) {
      rt_mutex_init(&m, "bobo_ota", RT_IPC_FLAG_PRIO);
      init = true;
    }
    rt_hw_interrupt_enable(l);
  }
  return &m;
}

struct Guard {
  Guard() { rt_mutex_take(lock(), RT_WAITING_FOREVER); }
  ~Guard() { rt_mutex_release(lock()); }
};

// U-12: every slot program goes through here (Update::write, writeRaw). The flash driver gets an internal-SRAM
// source only: the caller's buffer when it is in SRAM, else 256 B pieces copied into this static page buffer - no
// heap allocation anywhere on the write path (ota_src.h has the reasoning; v1939 after 3 h: "no memory for the
// 16384 B buffer" with SRAM fragmented). 256 B of .bss: RAM0 has ~5 KiB left, a page is the driver's own unit.
alignas(32) uint8_t g_page[src::kNorPage];
bool g_bounceNoted = false;  // one log line per update when the source is not in SRAM

bool programSlot(uint32_t addr, const void* data, size_t len) {
  Guard g;  // g_page is shared (rt_mutex: recursive for the owner; writeRaw already holds it)
  bool bounced = false;
  const bool ok = src::program(
      addr, static_cast<const uint8_t*>(data), len, g_page, sizeof(g_page),
      [](uint32_t a, const uint8_t* p, size_t n) { return rt_flash_write(a, p, static_cast<int>(n)); }, &bounced);
  if (bounced && !g_bounceNoted) {
    g_bounceNoted = true;
    rt_kprintf("BOBO-AB: flash source %08lx is not in SRAM: programming through the 256 B SRAM page buffer\n",
               static_cast<unsigned long>(reinterpret_cast<uintptr_t>(data)));
  }
  return ok;
}

// Before a slot becomes NEW: the first 8 bytes must be a vector table the bootloader will accept.
bool headOk(const uint8_t* head, const char* who) {
  src::Head h;
  h.feed(0, head, src::kHeadBytes);
  if (h.ok()) return true;
  rt_kprintf("BOBO-AB: %s: not a SiFli slot image (sp %08lx pc %08lx): refused, slot stays INVALID\n", who,
             static_cast<unsigned long>(h.word(0)), static_cast<unsigned long>(h.word(1)));
  return false;
}

}  // namespace

namespace sifli_detail {

const char* errorName(Error e) {
  switch (e) {
    case kOk: return "ok";
    case kNotConfirmed: return "running image not confirmed";
    case kTooBig: return "image too big";
    case kBusy: return "busy";
    case kFlash: return "flash error";
    case kVerify: return "verify failed";
    case kSequence: return "bad sequence";
    case kNoTarget: return "other slot not valid";
    default: return "?";
  }
}

Status status() {
  Guard g;
  const Record rec = readRecord();
  Status st;
  st.running = runningSlot();
  st.next = static_cast<Slot>(rec.r.boot);
  for (int i = 0; i < 2; ++i) {
    const uint8_t s = rec.r.state[i];
    st.state[i] = s >= BOBO_ST_NEW && s <= BOBO_ST_INVALID ? static_cast<State>(s) : kUnknown;
    st.length[i] = rec.r.len[i];
    st.crc32[i] = rec.r.crc[i];
  }
  st.seq = rec.r.seq;
  st.rollbacks = rec.r.rollbacks;
  st.rolledBack = rec.r.flags & BOBO_FL_ROLLED_BACK;
  st.badImage = rec.r.flags & BOBO_FL_BAD_IMAGE;
  st.hasRecord = rec.newest >= 0;
  st.slotSize = BOBO_SLOT_SIZE;
  return st;
}

// The running image is healthy: PENDING -> VALID (no write when already VALID); stops the trial watchdog.
Error confirmRunning() {
  Guard g;
  stopTrialWatchdog();
  Record rec = readRecord();
  const int run = static_cast<int>(runningSlot());
  if (rec.r.boot != run || rec.r.state[run] != BOBO_ST_PENDING) return kOk;
  rec.r.state[run] = BOBO_ST_VALID;
  rec.r.flags = 0;
  return writeRecord(rec) ? kOk : kFlash;
}

Error rollback() {
  Guard g;
  Record rec = readRecord();
  const int o = static_cast<int>(other(runningSlot()));
  if (rec.r.state[o] != BOBO_ST_VALID) return kNoTarget;
  rec.r.boot = static_cast<uint8_t>(o);
  rec.r.flags = 0;
  return writeRecord(rec) ? kOk : kFlash;
}

void reboot() {
  rt_kprintf("BOBO-AB: reboot\n");
  rt_thread_mdelay(50);
  rt_hw_cpu_reset();
}

}  // namespace sifli_detail

const char* stateName(State s) { return bobo_state_name(static_cast<uint8_t>(s)); }

// One open update at a time (the record allows one target).
static bool g_updateOpen = false;
namespace {
void resetRawWrite();  // slot-level layer below: a stream update supersedes an unfinished card write
}  // namespace

Error Update::begin(size_t imageSize) {
  Guard g;
  if (open_ || g_updateOpen) return kBusy;
  if (imageSize > BOBO_SLOT_SIZE) return kTooBig;
  Record rec = readRecord();
  const Slot run = runningSlot();
  if (rec.r.boot != static_cast<uint8_t>(run) || rec.r.state[static_cast<int>(run)] != BOBO_ST_VALID)
    return kNotConfirmed;
  target_ = other(run);
  const int t = static_cast<int>(target_);
  eraseUs = programUs = verifyUs = recordUs = 0;
  // Before the first erase: the slot is no longer a fallback for anything.
  if (rec.r.state[t] != BOBO_ST_INVALID || rec.r.len[t] || rec.r.crc[t]) {
    rec.r.state[t] = BOBO_ST_INVALID;
    rec.r.len[t] = 0;
    rec.r.crc[t] = 0;
    if (!writeRecord(rec, &recordUs)) return kFlash;
  }
  if (target_ == Slot::A && !aliasProbe()) return kFlash;
  resetRawWrite();
  size_ = static_cast<uint32_t>(imageSize);  // 0 = unknown: the image ends at finish()
  written_ = 0;
  verified_ = false;
  erasedTo_ = slotAddr(target_);
  crc_ = 0;
  memset(head_, 0, sizeof(head_));
  g_bounceNoted = false;
  open_ = true;
  g_updateOpen = true;
  return kOk;
}

Error Update::write(const void* data, size_t len) {
  if (!open_) return kSequence;
  const uint32_t limit = size_ ? size_ : BOBO_SLOT_SIZE;
  if (written_ + len > limit) {
    abort();
    return size_ ? kSequence : kTooBig;
  }
  const uint32_t base = slotAddr(target_);
  const uint32_t end = base + written_ + static_cast<uint32_t>(len);
  while (erasedTo_ < end) {
    const uint64_t t0 = os::now_us();
    const bool ok = rt_flash_erase(erasedTo_, kBlock) == RT_EOK;
    eraseUs += os::now_us() - t0;
    if (!ok) {
      abort();
      return kFlash;
    }
    erasedTo_ += kBlock;
  }
  const uint64_t t0 = os::now_us();
  const bool programmed = programSlot(base + written_, data, len);
  programUs += os::now_us() - t0;
  if (!programmed) {
    abort();
    return kFlash;
  }
  for (size_t i = 0; i < len && written_ + i < sizeof(head_); ++i)
    head_[written_ + i] = static_cast<const uint8_t*>(data)[i];
  crc_ = bobo_crc32_update(crc_, data, len);
  written_ += static_cast<uint32_t>(len);
  return kOk;
}

Error Update::finish() {
  const Error e = verify();
  return e == kOk ? commit() : e;
}

// finish(), first half: close the write and check it (slot B: read-back CRC).
Error Update::verify() {
  Guard g;
  if (!open_ || !written_ || (size_ && written_ != size_)) {
    abort();
    return kSequence;
  }
  const uint32_t size = written_;
  open_ = false;
  g_updateOpen = false;
  // U-12: a wrong file (ESP image, truncated header, data) never becomes NEW - the bootloader would refuse it too,
  // but only after a reboot and with BAD-IMAGE recorded.
  if (written_ < src::kHeadBytes || !headOk(head_, "verify")) return kVerify;
  if (target_ == Slot::B) {
    // Slot B is outside the alias window when running from A: read it back.
    const uint64_t t0 = os::now_us();
    SCB_InvalidateDCache_by_Addr(reinterpret_cast<void*>(BOBO_SLOT_B_ADDR), static_cast<int32_t>(size));
    const uint32_t c = bobo_crc32_update(0, reinterpret_cast<const void*>(BOBO_SLOT_B_ADDR), size);
    verifyUs = os::now_us() - t0;
    rt_kprintf("BOBO-AB: verify slot B: crc %08lx/%08lx (%lu ms)\n", static_cast<unsigned long>(c),
               static_cast<unsigned long>(crc_), static_cast<unsigned long>(verifyUs / 1000));
    if (c != crc_) return kVerify;
  } else {
    // Running from B the alias hides slot A: the bootloader checks the CRC
    // (physical read) before it starts the new image.
    rt_kprintf("BOBO-AB: slot A read-back deferred to the bootloader CRC check\n");
  }
  verified_ = true;
  return kOk;
}

// finish(), second half: the verified image becomes the next boot (NEW: the bootloader checks its CRC, starts it
// PENDING with the trial watchdog; confirmRunning() makes it VALID).
Error Update::commit() {
  Guard g;
  if (!verified_) return kSequence;
  verified_ = false;
  Record rec = readRecord();
  const int t = static_cast<int>(target_);
  rec.r.state[t] = BOBO_ST_NEW;
  rec.r.len[t] = written_;
  rec.r.crc[t] = crc_;
  rec.r.boot = static_cast<uint8_t>(target_);
  rec.r.flags = 0;
  if (!writeRecord(rec, &recordUs)) return kFlash;
  return kOk;
}

// The target stays INVALID (begin() recorded it before the first erase).
void Update::abort() {
  if (open_) g_updateOpen = false;
  open_ = false;
  verified_ = false;
}

// ---- slot-level layer (<bobo/ota.h> port/ota 83f8ca12; OtaUpdater, FirmwareFlasher, SdFirmwareUpdateActivity) --
namespace {

const Partition kSlots[2] = {{"slot_a", BOBO_SLOT_A_ADDR, BOBO_SLOT_SIZE, Slot::A},
                             {"slot_b", BOBO_SLOT_B_ADDR, BOBO_SLOT_SIZE, Slot::B}};
constexpr Handle kHandle = 1;  // the one open beginWrite
Update g_slotWrite;

// The card flasher's raw write of the inactive slot (eraseRaw / writeRaw ... switchBoot).
struct RawWrite {
  int slot = -1;  // -1: none begun
  bool sequential = true;
  uint32_t next = 0, end = 0, crc = 0;
  src::Head head;  // U-12: bytes 0..7 as written (switchBoot refuses a non-slot image)
};
RawWrite g_raw;

void resetRawWrite() { g_raw = RawWrite{}; }

// Slot A's physical range is behind the MPI2 alias while running from B (reads return B).
bool hidden(const Partition* p) { return p->slot == Slot::A && runningSlot() == Slot::B; }

bool isSlot(const Partition* p) { return p == &kSlots[0] || p == &kSlots[1]; }

bool inSlot(const Partition* p, size_t off, size_t len) { return off <= p->size && len <= p->size - off; }

// The first erase of a card update: like Update::begin (running image VALID; target INVALID before it is touched;
// alias probe when it is A).
Error rawBegin(const Partition* p) {
  if (g_updateOpen) return kBusy;
  Record rec = readRecord();
  const Slot run = runningSlot();
  if (p->slot == run) return kSequence;
  if (rec.r.boot != static_cast<uint8_t>(run) || rec.r.state[static_cast<int>(run)] != BOBO_ST_VALID)
    return kNotConfirmed;
  const int t = static_cast<int>(p->slot);
  if (rec.r.state[t] != BOBO_ST_INVALID || rec.r.len[t] || rec.r.crc[t]) {
    rec.r.state[t] = BOBO_ST_INVALID;
    rec.r.len[t] = 0;
    rec.r.crc[t] = 0;
    if (!writeRecord(rec)) return kFlash;
  }
  if (p->slot == Slot::A && !aliasProbe()) return kFlash;
  g_raw = RawWrite{};
  g_raw.slot = t;
  g_bounceNoted = false;
  return kOk;
}

}  // namespace

namespace sifli_detail {

const Partition* nextPartition() { return &kSlots[static_cast<int>(other(runningSlot()))]; }
const Partition* runningPartition() { return &kSlots[static_cast<int>(runningSlot())]; }

Error beginWrite(const Partition* p, size_t imageSize, Handle* h) {
  if (!h || p != nextPartition()) return kSequence;
  const Error e = g_slotWrite.begin(imageSize == kSizeUnknown ? 0 : imageSize);
  if (e == kOk) {
    g_raw = RawWrite{};  // the stream update owns the slot now
    *h = kHandle;
  }
  return e;
}

Error writeData(Handle h, const void* data, size_t len) {
  return h == kHandle ? g_slotWrite.write(data, len) : kSequence;
}

Error endWrite(Handle h) { return h == kHandle ? g_slotWrite.verify() : kSequence; }

Error abortWrite(Handle h) {
  if (h != kHandle) return kSequence;
  g_slotWrite.abort();
  return kOk;
}

// After endWrite: the verified image (Update::commit). Otherwise ESP-IDF's meaning: boot a slot holding a valid image.
Error setBootPartition(const Partition* p) {
  if (!isSlot(p)) return kSequence;
  if (g_slotWrite.verified() && g_slotWrite.target() == p->slot) return g_slotWrite.commit();
  Guard g;
  Record rec = readRecord();
  const int s = static_cast<int>(p->slot);
  if (rec.r.state[s] != BOBO_ST_VALID) return kNoTarget;
  if (rec.r.boot == s) return kOk;
  rec.r.boot = static_cast<uint8_t>(s);
  rec.r.flags = 0;
  return writeRecord(rec) ? kOk : kFlash;
}

Error readRaw(const Partition* p, size_t offset, void* dst, size_t len) {
  if (!isSlot(p) || !dst || !inSlot(p, offset, len)) return kSequence;
  if (hidden(p)) return kFlash;
  const uint32_t a = p->address + static_cast<uint32_t>(offset);
  SCB_InvalidateDCache_by_Addr(reinterpret_cast<void*>(a & ~31u), static_cast<int32_t>(len + (a & 31u)));
  memcpy(dst, reinterpret_cast<const void*>(a), len);
  return kOk;
}

Error eraseRaw(const Partition* p, size_t offset, size_t len) {
  Guard g;
  if (!isSlot(p) || p != nextPartition() || offset % kEraseUnit || len % kEraseUnit || !inSlot(p, offset, len))
    return kSequence;
  if (g_raw.slot != static_cast<int>(p->slot) || offset == 0) {
    const Error e = rawBegin(p);
    if (e != kOk) return e;
  }
  uint32_t a = p->address + static_cast<uint32_t>(offset);
  const uint32_t end = a + static_cast<uint32_t>(len);
  while (a < end) {
    const uint32_t step = (a % kBlock == 0 && end - a >= kBlock) ? kBlock : static_cast<uint32_t>(kEraseUnit);
    if (rt_flash_erase(a, static_cast<int>(step)) != RT_EOK) return kFlash;
    a += step;
  }
  return kOk;
}

Error writeRaw(const Partition* p, size_t offset, const void* src, size_t len) {
  Guard g;
  if (!isSlot(p) || !src || p != nextPartition() || !inSlot(p, offset, len)) return kSequence;
  if (g_raw.slot != static_cast<int>(p->slot)) return kSequence;  // eraseRaw first
  if (!len) return kOk;
  const uint32_t a = p->address + static_cast<uint32_t>(offset);
  if (!programSlot(a, src, len)) return kFlash;
  g_raw.head.feed(offset, src, len);
  if (g_raw.sequential && offset == g_raw.next) {
    g_raw.crc = bobo_crc32_update(g_raw.crc, src, len);
    g_raw.next += static_cast<uint32_t>(len);
  } else {
    g_raw.sequential = false;
  }
  if (offset + len > g_raw.end) g_raw.end = static_cast<uint32_t>(offset + len);
  return kOk;
}

// The card flasher's switch: NEW with the length and CRC of what writeRaw wrote from offset 0 on (the bootloader
// checks the CRC before it starts the image), boot = it. Slot B is read back first.
bool switchBoot(const Partition* p) {
  Guard g;
  if (!isSlot(p) || p != nextPartition() || g_raw.slot != static_cast<int>(p->slot) || !g_raw.sequential ||
      !g_raw.end || g_raw.next != g_raw.end) {
    rt_kprintf("BOBO-AB: switchBoot refused: no complete sequential write of slot %c\n", 'A' + static_cast<int>(p->slot));
    return false;
  }
  if (!g_raw.head.ok() && !headOk(g_raw.head.b, "switchBoot")) return false;
  if (p->slot == Slot::B) {
    SCB_InvalidateDCache_by_Addr(reinterpret_cast<void*>(BOBO_SLOT_B_ADDR), static_cast<int32_t>(g_raw.end));
    const uint32_t c = bobo_crc32_update(0, reinterpret_cast<const void*>(BOBO_SLOT_B_ADDR), g_raw.end);
    rt_kprintf("BOBO-AB: verify slot B: crc %08lx/%08lx\n", static_cast<unsigned long>(c),
               static_cast<unsigned long>(g_raw.crc));
    if (c != g_raw.crc) return false;
  }
  Record rec = readRecord();
  const int t = static_cast<int>(p->slot);
  rec.r.state[t] = BOBO_ST_NEW;
  rec.r.len[t] = g_raw.end;
  rec.r.crc[t] = g_raw.crc;
  rec.r.boot = static_cast<uint8_t>(t);
  rec.r.flags = 0;
  const bool ok = writeRecord(rec);
  g_raw = RawWrite{};
  return ok;
}

}  // namespace sifli_detail
// Test hook (console `bobo_ab stress N [quiet]`): rewrite the current record N times.
// quiet: no per-write lines (so a cut lands inside erase/program most of the time).
extern "C" int bobo_ota_stress(int n, int quiet) {
  Guard g;
  Record rec = readRecord();
  if (quiet == 2) {
    // erase-only: erase the sector that does not hold the newest record, n times
    // (power-cut tests aimed at an erase in progress; the newest record is never touched).
    const int target = rec.newest < 0 ? 1 : 1 - rec.newest;
    const uint32_t addr = BOBO_BOOTSEL_ADDR + static_cast<uint32_t>(target) * BOBO_BOOTSEL_SECTOR;
    const uint64_t t0 = os::now_us();
    rt_kprintf("BOBO-AB: stress erase-only sector %d (%#lx), record seq=%lu stays in sector %d\n", target,
               static_cast<unsigned long>(addr), static_cast<unsigned long>(rec.r.seq), rec.newest);
    for (int i = 0; i < n; ++i) {
      if (rt_flash_erase(addr, BOBO_BOOTSEL_SECTOR) != RT_EOK) return -1;
      if ((i + 1) % 200 == 0)
        rt_kprintf("BOBO-AB: stress erased %d, %lu us each\n", i + 1,
                   static_cast<unsigned long>((os::now_us() - t0) / static_cast<uint64_t>(i + 1)));
    }
    return 0;
  }
  if (quiet) rt_kprintf("BOBO-AB: stress quiet from seq=%lu\n", static_cast<unsigned long>(rec.r.seq + 1));
  for (int i = 0; i < n; ++i) {
    if (!quiet) rt_kprintf("BOBO-AB: stress %d/%d seq=%lu\n", i + 1, n, static_cast<unsigned long>(rec.r.seq + 1));
    if (quiet) {
      const int target = rec.newest < 0 ? 0 : 1 - rec.newest;
      const uint32_t addr = BOBO_BOOTSEL_ADDR + static_cast<uint32_t>(target) * BOBO_BOOTSEL_SECTOR;
      rec.r.seq += 1;
      rec.r.crc32 = bobo_bootsel_crc(&rec.r);
      alignas(4) static bobo_bootsel_t buf;
      buf = rec.r;
      if (rt_flash_erase(addr, BOBO_BOOTSEL_SECTOR) != RT_EOK ||
          rt_flash_write(addr, reinterpret_cast<const uint8_t*>(&buf), sizeof(buf)) != static_cast<int>(sizeof(buf)) ||
          memcmp(reinterpret_cast<const void*>(addr), &buf, sizeof(buf)) != 0) {
        rt_kprintf("BOBO-AB: stress write seq=%lu FAILED\n", static_cast<unsigned long>(rec.r.seq));
        return -1;
      }
      rec.newest = target;
      if ((i + 1) % 100 == 0) rt_kprintf("BOBO-AB: stress done seq=%lu\n", static_cast<unsigned long>(rec.r.seq));
    } else if (!writeRecord(rec)) {
      return -1;
    }
  }
  return 0;
}

// Test hook (console `bobo_ab erase`, SF-M4 power-cut trials aimed at an app-slot erase):
// what Update::begin() + write() do to the inactive slot, without data: record the target
// INVALID, then erase the whole slot in 64 KiB blocks (progress every 1 MiB).
// Timing with the DWT cycle counter: the RT-Thread tick (os::now_us) stands still while the
// flash driver holds interrupts off during an erase, so it under-reports flash work.
static uint32_t cyc_now() {
  if (!(DWT->CTRL & DWT_CTRL_CYCCNTENA_Msk)) {
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
  }
  return DWT->CYCCNT;
}

extern "C" int bobo_ota_erase_inactive(int passes, int unit) {
  Guard g;
  Record rec = readRecord();
  const Slot run = runningSlot();
  const Slot target = other(run);
  const int t = static_cast<int>(target);
  if (rec.r.state[static_cast<int>(run)] != BOBO_ST_VALID) return -1;
  if (rec.r.boot != static_cast<uint8_t>(run)) {
    // A finished but not yet started update (NEW, after `ota ... noreboot`): cancel it.
    if (rec.r.state[t] != BOBO_ST_NEW) return -1;
    rec.r.boot = static_cast<uint8_t>(run);
    rec.r.state[t] = BOBO_ST_EMPTY;  // forces the INVALID write below
  }
  if (rec.r.state[t] != BOBO_ST_INVALID || rec.r.len[t] || rec.r.crc[t]) {
    rec.r.state[t] = BOBO_ST_INVALID;
    rec.r.len[t] = 0;
    rec.r.crc[t] = 0;
    if (!writeRecord(rec)) return -2;
  }
  const uint32_t base = slotAddr(target);
  const uint32_t cyc_per_us = HAL_RCC_GetHCLKFreq(CORE_ID_HCPU) / 1000000u;
  if (passes < 1) passes = 1;
  // unit: 64 KiB block erases (D8h, what Update::write does) or 4 KiB sector erases (20h).
  const uint32_t step = unit == 4 ? 0x1000u : kBlock;
  rt_kprintf("BOBO-AB: erase slot %c start (%d passes, %lu KiB units)\n", 'A' + t, passes,
             static_cast<unsigned long>(step >> 10));
  for (int p = 0; p < passes; ++p) {
    uint64_t cyc = 0;
    for (uint32_t off = 0; off < BOBO_SLOT_SIZE; off += step) {
      const uint32_t c0 = cyc_now();
      if (rt_flash_erase(base + off, static_cast<int>(step)) != RT_EOK) return -3;
      cyc += cyc_now() - c0;
    }
    rt_kprintf("BOBO-AB: erase slot %c pass %d done %lu ms (DWT)\n", 'A' + t, p + 1,
               static_cast<unsigned long>(cyc / cyc_per_us / 1000u));
  }
  // Blank check through XIP (the target slot is outside the alias window or physical = itself
  // when running from A; when running from B, slot A is hidden by the alias: skip).
  if (target == Slot::B) {
    const uint32_t c0 = cyc_now();
    SCB_InvalidateDCache_by_Addr(reinterpret_cast<void*>(base), static_cast<int32_t>(BOBO_SLOT_SIZE));
    const uint32_t* w = reinterpret_cast<const uint32_t*>(base);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < BOBO_SLOT_SIZE / 4; ++i) bad += w[i] != 0xFFFFFFFFu;
    rt_kprintf("BOBO-AB: erase slot B blank check: %lu non-blank words (%lu ms)\n", static_cast<unsigned long>(bad),
               static_cast<unsigned long>((cyc_now() - c0) / cyc_per_us / 1000u));
  }
  rt_kprintf("BOBO-AB: erase slot %c done\n", 'A' + t);
  return 0;
}

extern "C" int bobo_flash_sr1(void);  // hal/sifli/flash_wp.cpp

// Boot diagnostics for the power-cut tests: both record sectors, the CRC of
// the static boot area (ftab 32 KiB + bootloader 64 KiB) and the NOR SR1 (block protection).
extern "C" void bobo_ota_diag(void) {
  char line[200];
  int n = snprintf(line, sizeof(line), "BOBO-AB: diag");
  for (int s = 0; s < 2; ++s) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(BOBO_BOOTSEL_ADDR + s * BOBO_BOOTSEL_SECTOR);
    SCB_InvalidateDCache_by_Addr(const_cast<uint8_t*>(p), BOBO_BOOTSEL_SECTOR);
    bobo_bootsel_t r;
    memcpy(&r, p, sizeof(r));
    uint32_t zeros = 0, nonff = 0;
    for (uint32_t i = 0; i < BOBO_BOOTSEL_SECTOR; ++i) {
      zeros += p[i] == 0;
      nonff += p[i] != 0xFF;
    }
    if (bobo_bootsel_ok(&r))
      n += snprintf(line + n, sizeof(line) - n, " s%d=valid:%lu", s, static_cast<unsigned long>(r.seq));
    else
      n += snprintf(line + n, sizeof(line) - n, " s%d=invalid(nonFF=%lu,zero=%lu)", s, static_cast<unsigned long>(nonff),
                    static_cast<unsigned long>(zeros));
  }
  SCB_InvalidateDCache_by_Addr(reinterpret_cast<void*>(BOBO_FLASH_BASE), 0x8000);
  SCB_InvalidateDCache_by_Addr(reinterpret_cast<void*>(BOBO_FLASH_BASE + 0x10000), 0x10000);
  const uint32_t ftab = bobo_crc32_update(0, reinterpret_cast<const void*>(BOBO_FLASH_BASE), 0x8000);
  const uint32_t bl = bobo_crc32_update(0, reinterpret_cast<const void*>(BOBO_FLASH_BASE + 0x10000), 0x10000);
  snprintf(line + n, sizeof(line) - n, " ftab=%08lx bl=%08lx wp=%02x\n", static_cast<unsigned long>(ftab),
           static_cast<unsigned long>(bl), bobo_flash_sr1());
  rt_kprintf("%s", line);
}

}  // namespace bobo::ota

#endif  // BOBO_AB_LAYOUT
