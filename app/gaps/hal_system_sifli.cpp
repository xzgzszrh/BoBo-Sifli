// bobo-sifli SF-GAPS: HalSystem (lib/hal/HalSystem.h) on SiFli - BoBo's crash report. ESP32 keeps the panic reason,
// the faulting registers, a 1 KiB stack window and the ELF app in front in RTC_NOINIT memory across the panic reset;
// at the next boot checkPanic() writes /crash_report.txt + /crash_report.json (sdpaths) and main.cpp opens
// CrashActivity. SiFli keeps the same record in retained PSRAM .bss (the area SF-PWR's reset marker uses: a warm
// reset - SYSRSTREQ, IWDT - leaves it; a power loss leaves garbage, which the magic words reject). The D-cache is
// write-back over PSRAM: every write is cleaned, the boot read is invalidated first. The record is filled by
// app/fault_sifli.cpp's hooks (assert: the message; HardFault/MemManage/BusFault/UsageFault: the message plus the
// stacked registers, CFSR/HFSR/MMFAR/BFAR and the stack window) before they reset. Same text and JSON layout as
// ESP32's lib/hal/HalSystem.cpp; "arch" is "armv8m", the registers are named for Cortex-M33 (pc, lr, sp, cfsr...).
// No RAM log ring on SiFli (shim/m6/Logging.h getLastLogs() is ""): "Last logs" stays empty.
#include <HalSystem.h>
#include <Logging.h>
#include <SdPaths.h>
#include <bobo/power.h>
#include <bobo/storage.h>
#include <rthw.h>
#include <rtthread.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "board.h"
#include "mem_section.h"

namespace {
constexpr uint32_t kCaptureMagic = 0x50414E49u;  // ESP32's PANIC_CAPTURE_MAGIC
constexpr uint32_t kRegsMagic = 0x52454753u;     // PANIC_REGS_MAGIC
constexpr uint32_t kAppMagic = 0x41505052u;      // PANIC_APP_MAGIC
constexpr int kStackDepth = 32;                  // MAX_PANIC_STACK_DEPTH
struct Regs {
  uint32_t valid;
  uint32_t pc, lr, sp, xpsr, excReturn, cfsr, hfsr, mmfar, bfar;
  char thread[RT_NAME_MAX + 1];
};
struct Record {
  uint32_t captureMarker;
  char message[256];
  Regs regs;
  HalSystem::StackFrame stack[kStackDepth];
  HalSystem::AppRecord app;
  uint32_t appMagic;
};
}  // namespace

L2_RET_BSS_SECT_BEGIN(bobo_panic_record)
ALIGN(32) static Record g_rec L2_RET_BSS_SECT(bobo_panic_record);
L2_RET_BSS_SECT_END

namespace {
void flush() {
  SCB_CleanDCache_by_Addr(reinterpret_cast<uint32_t*>(&g_rec), sizeof(g_rec));
  __DSB();
}

bool readable(uint32_t a, uint32_t n) {
  // HPSYS SRAM and the PSRAM the thread stacks live in (main.elf: .RW_PSRAM1 at 0x60000000, 6.6 MB used of 8 MB).
  const auto in = [&](uint32_t lo, uint32_t hi) { return a >= lo && a <= hi - n; };
  return (a & 3) == 0 && (in(0x20000000u, 0x20080000u) || in(0x60000000u, 0x60800000u));
}

void copyText(char* dst, size_t cap, const char* src) {
  size_t i = 0;
  for (; src && src[i] && i + 1 < cap; ++i) dst[i] = src[i];
  dst[i] = 0;
}

std::string hex32(const uint32_t value) {
  char buffer[11];
  snprintf(buffer, sizeof(buffer), "0x%08X", static_cast<unsigned>(value));
  return buffer;
}

bool appRecorded() { return g_rec.appMagic == kAppMagic && g_rec.app.regionCount <= HalSystem::AppRecord::kMaxRegions; }

bool inAppCode(const uint32_t address) {
  if (!appRecorded() || g_rec.app.regionCount == 0) return false;
  const HalSystem::AppRegion& code = g_rec.app.regions[0];
  return address >= code.addr && address - code.addr < code.size;
}

std::string sha256Hex(const uint8_t* digest) {
  std::string out;
  char two[3];
  for (int i = 0; i < 32; ++i) {
    snprintf(two, sizeof(two), "%02x", digest[i]);
    out += two;
  }
  return out;
}

const char* resetReasonName() {
  using R = bobo::power::ResetReason;
  switch (bobo::power::resetReason()) {
    case R::Panic: return "PANIC (exception/abort)";
    case R::Watchdog: return "WDT (other)";
    case R::Brownout: return "BROWNOUT";
    case R::PowerOn: return "POWERON";
    case R::Software: return "SW";
    case R::Wake: return "DEEPSLEEP";
  }
  return "OTHER";
}

std::string appSummary() {
  std::string out;
  if (g_rec.regs.valid == kRegsMagic) {
    out += "\n\nRegisters: PC=" + hex32(g_rec.regs.pc) + " LR=" + hex32(g_rec.regs.lr) + " SP=" + hex32(g_rec.regs.sp) +
           " xPSR=" + hex32(g_rec.regs.xpsr) + " CFSR=" + hex32(g_rec.regs.cfsr) + " HFSR=" + hex32(g_rec.regs.hfsr) +
           " MMFAR=" + hex32(g_rec.regs.mmfar) + " BFAR=" + hex32(g_rec.regs.bfar) + "\nThread: " + g_rec.regs.thread;
  }
  if (appRecorded()) {
    auto& app = g_rec.app;
    app.id[sizeof(app.id) - 1] = '\0';
    app.version[sizeof(app.version) - 1] = '\0';
    out += "\n\nApp: " + std::string(app.id) + " " + app.version + (app.running ? " (running)" : " (exited)") +
           " sha256=" + sha256Hex(app.sha256);
    for (int i = 0; i < app.regionCount; ++i)
      out += "\n  region " + std::to_string(i) + ": " + hex32(app.regions[i].addr) + " size " +
             std::to_string(app.regions[i].size) + " = app.elf " + hex32(app.regions[i].link);
    if (g_rec.regs.valid == kRegsMagic)
      out += inAppCode(g_rec.regs.pc) ? "\nThe PC is in the app's code." : "\nThe PC is not in the app's code.";
  }
  return out;
}

void appendJsonString(std::string& out, const char* text, const size_t cap) {
  out += '"';
  for (size_t i = 0; i < cap && text[i]; ++i) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    if (c == '"' || c == '\\') {
      out += '\\';
      out += static_cast<char>(c);
    } else if (c == '\n') {
      out += "\\n";
    } else if (c < 0x20) {
      char esc[8];
      snprintf(esc, sizeof(esc), "\\u%04x", c);
      out += esc;
    } else {
      out += static_cast<char>(c);
    }
  }
  out += '"';
}
}  // namespace

// --- capture (app/fault_sifli.cpp, interrupts off, just before the reset) -----------------------------------------

extern "C" void bobo_sifli_panic_assert(const char* ex, const char* func, unsigned line) {
  snprintf(g_rec.message, sizeof(g_rec.message), "assert (%s) at %s:%u", ex ? ex : "", func ? func : "?", line);
  g_rec.regs.valid = 0;
  g_rec.stack[0].sp = 0;
  g_rec.captureMarker = kCaptureMagic;
  flush();
}

// info = RT-Thread's exception_info (libcpu/arm/Cortex-M33/cpuport.c): exc_return, then the saved stack_frame -
// flag (hard-float builds), psplim, r4..r11, then the hardware frame r0 r1 r2 r3 r12 lr pc xpsr.
extern "C" void bobo_sifli_panic_exception(const uint32_t* info, const char* thread) {
#if defined(__VFP_FP__) && !defined(__SOFTFP__)
  constexpr int kHw = 1 + 1 + 1 + 8;  // exc_return, flag, psplim, r4..r11
#else
  constexpr int kHw = 1 + 1 + 8;
#endif
  const uint32_t* hw = info + kHw;
  Regs& r = g_rec.regs;
  r.excReturn = info[0];
  r.lr = hw[5];
  r.pc = hw[6];
  r.xpsr = hw[7];
  // The stack pointer before the exception, as cpuport.c's handle_exception computes it.
  uint32_t sp = reinterpret_cast<uint32_t>(hw + 8);
  if (!(r.excReturn & 0x10)) sp += 18 * 4;  // an FPU context was stacked too (s0-s15, fpscr, reserved)
  if (r.xpsr & 0x200) sp += 4;              // stack realignment
  r.sp = sp;
  r.cfsr = SCB->CFSR;
  r.hfsr = SCB->HFSR;
  r.mmfar = SCB->MMFAR;
  r.bfar = SCB->BFAR;
  copyText(r.thread, sizeof(r.thread), thread);
  r.valid = kRegsMagic;
  snprintf(g_rec.message, sizeof(g_rec.message), "%s on %s", (r.hfsr & (1u << 30)) ? "HardFault (forced)" : "fault",
           thread ? thread : "?");
  int depth = 0;
  constexpr uint32_t kWindow = 1024;
  if (readable(sp, kWindow)) {
    for (uint32_t x = 0; x < kWindow && depth < kStackDepth; x += 8 * sizeof(uint32_t), ++depth) {
      const uint32_t* spp = reinterpret_cast<const uint32_t*>(sp + x);
      g_rec.stack[depth].sp = sp + x;
      for (int y = 0; y < 8; ++y) g_rec.stack[depth].spp[y] = spp[y];
    }
  }
  if (depth < kStackDepth) g_rec.stack[depth].sp = 0;
  g_rec.captureMarker = kCaptureMagic;
  flush();
}

// --- HalSystem --------------------------------------------------------------------------------------------------

namespace HalSystem {

void begin() {
  SCB_InvalidateDCache_by_Addr(reinterpret_cast<uint32_t*>(&g_rec), sizeof(g_rec));
  if (!isRebootFromPanic()) clearPanic();
}

void checkPanic() {
  if (!isRebootFromPanic()) return;
  const std::string info = getPanicInfo(true);
  const std::string json = getPanicJson();
  if (auto twin = bobo::storage::open(sdpaths::kCrashReportJson, O_WRONLY | O_CREAT | O_TRUNC)) {
    twin.write(json.data(), json.size());
    twin.close();
  }
  auto file = bobo::storage::open(sdpaths::kCrashReport, O_WRONLY | O_CREAT | O_TRUNC);
  if (file) {
    const size_t written = file.write(info.c_str(), info.size());
    file.close();
    if (written == info.size()) {
      g_rec.captureMarker = 0;  // keep the record for CrashActivity; a later watchdog reset is not this panic
      flush();
      LOG_INF("SYS", "Dumped panic info to SD card");
    } else {
      LOG_ERR("SYS", "Failed to write complete crash report (%u of %u bytes)", static_cast<unsigned>(written),
              static_cast<unsigned>(info.size()));
    }
  } else {
    LOG_ERR("SYS", "Failed to open crash_report.txt for writing");
  }
}

void clearPanic() {
  g_rec.captureMarker = 0;
  g_rec.message[0] = '\0';
  g_rec.regs.valid = 0;
  g_rec.appMagic = 0;
  for (int i = 0; i < kStackDepth; ++i) g_rec.stack[i].sp = 0;
  flush();
  clearLastLogs();
}

std::string getPanicInfo(bool full) {
  g_rec.message[sizeof(g_rec.message) - 1] = '\0';
  if (!full) return g_rec.message;
  std::string info;
  info += "BoBo version: " CROSSPOINT_VERSION;
  info += "\n\nReset reason: " + std::string(resetReasonName());
  info += "\n\nPanic reason: " + std::string(g_rec.message);
  info += appSummary();
  info += "\n\nLast logs:\n" + getLastLogs();
  info += "\n\nStack memory:\n";
  char word[12];
  for (int i = 0; i < kStackDepth && g_rec.stack[i].sp != 0; i++) {
    snprintf(word, sizeof(word), "0x%08X", static_cast<unsigned>(g_rec.stack[i].sp));
    info += std::string(word) + ": ";
    for (int j = 0; j < 8; j++) {
      snprintf(word, sizeof(word), "0x%08X ", static_cast<unsigned>(g_rec.stack[i].spp[j]));
      info += word;
    }
    info += "\n";
  }
  return info;
}

void setApp(const AppRecord& record) {
  g_rec.app = record;
  g_rec.app.id[sizeof(g_rec.app.id) - 1] = '\0';
  g_rec.app.version[sizeof(g_rec.app.version) - 1] = '\0';
  if (g_rec.app.regionCount > AppRecord::kMaxRegions) g_rec.app.regionCount = AppRecord::kMaxRegions;
  g_rec.appMagic = kAppMagic;
  flush();
}

void setAppRunning(const bool running) {
  if (g_rec.appMagic != kAppMagic) return;
  g_rec.app.running = running;
  flush();
}

std::string getPanicJson() {
  std::string out = "{\"version\":";
  appendJsonString(out, CROSSPOINT_VERSION, 64);
  out += ",\"arch\":\"armv8m\"";
  out += ",\"reset_reason\":";
  appendJsonString(out, resetReasonName(), 64);
  out += ",\"panic_reason\":";
  appendJsonString(out, g_rec.message, sizeof(g_rec.message));
  if (g_rec.regs.valid == kRegsMagic) {
    const Regs& r = g_rec.regs;
    out += ",\"regs\":{\"pc\":\"" + hex32(r.pc) + "\",\"lr\":\"" + hex32(r.lr) + "\",\"sp\":\"" + hex32(r.sp) +
           "\",\"xpsr\":\"" + hex32(r.xpsr) + "\",\"cfsr\":\"" + hex32(r.cfsr) + "\",\"hfsr\":\"" + hex32(r.hfsr) +
           "\",\"mmfar\":\"" + hex32(r.mmfar) + "\",\"bfar\":\"" + hex32(r.bfar) + "\"}";
    out += ",\"backtrace\":[\"" + hex32(r.pc) + "\",\"" + hex32(r.lr) + "\"]";
    out += std::string(",\"in_app\":") + (inAppCode(r.pc) ? "true" : "false");
    out += ",\"thread\":";
    appendJsonString(out, r.thread, sizeof(r.thread));
  }
  if (appRecorded()) {
    const AppRecord& app = g_rec.app;
    out += ",\"app\":{\"id\":";
    appendJsonString(out, app.id, sizeof(app.id));
    out += ",\"version\":";
    appendJsonString(out, app.version, sizeof(app.version));
    out += ",\"sha256\":\"" + sha256Hex(app.sha256) + "\"";
    out += std::string(",\"running\":") + (app.running ? "true" : "false");
    out += ",\"regions\":[";
    for (int i = 0; i < app.regionCount; ++i) {
      const AppRegion& rg = app.regions[i];
      out += std::string(i ? "," : "") + "{\"addr\":\"" + hex32(rg.addr) + "\",\"size\":" + std::to_string(rg.size) +
             ",\"link\":\"" + hex32(rg.link) + "\"}";
    }
    out += "]}";
  }
  out += ",\"stack\":[";
  for (int i = 0; i < kStackDepth && g_rec.stack[i].sp != 0; i++) {
    out += std::string(i ? "," : "") + "{\"sp\":\"" + hex32(g_rec.stack[i].sp) + "\",\"words\":[";
    for (int j = 0; j < 8; j++) out += std::string(j ? "," : "") + "\"" + hex32(g_rec.stack[i].spp[j]) + "\"";
    out += "]}";
  }
  out += "],\"logs\":";
  const std::string logs = getLastLogs();
  appendJsonString(out, logs.c_str(), logs.size());
  out += "}\n";
  return out;
}

bool isRebootFromPanic() {
  const auto reason = bobo::power::resetReason();
  if (reason == bobo::power::ResetReason::Panic) return true;
  return reason == bobo::power::ResetReason::Watchdog && g_rec.captureMarker == kCaptureMagic;
}

}  // namespace HalSystem
