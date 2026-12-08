// bobo-sifli SF-USERFIX (11-23): the TF card on SiFli - which volume is mounted and how (hal/sifli/sd_volume.h),
// the "card view" block device, the card state the UI shows, card-detect hot-plug, and the console `bobo_sd`.
//
// Mount (fs.cpp mountSd -> chooseDevice): the card's sectors are read (never written) and planned:
//   Native - the SDK's FatFs mounts the raw card "sd1" itself (every card that mounted before: unchanged path);
//   View   - FatFs would refuse a volume that SdFat (ESP32 BoBo) or a lenient scan accepts: "sdvol", a block device
//            that starts at the volume and shows its boot sector with only FatFs's detection bytes normalised, in
//            RAM. Its sector 0 is never written (writes there are refused), erase/trim are refused (they would
//            carry view-relative sector numbers);
//   NoFs   - nothing BoBo can read: not mounted, CardState::Unreadable (the UI says so; nothing is formatted).
// Hot-plug: card detect = PA51 (R56 pull-up; low = card in; boot log "TF detect level 0" with a card). A worker
// debounces both edges (IRQ + 1 s poll). Removal: under the storage lock the FAT is unmounted first (no write can
// reach the gone card, and none lands in the internal LittleFS's /sd directory through a stale mount), then the
// SDK's detector frees the card (mmcsd_change: rt_mmcsd_blk_remove unregisters sd1). Insertion: the detector
// probes (mmcsd_change, host->card == NULL), sd1 comes back, the mount plan runs again. The UI loop takes the
// event (takeCardEvent) and reloads what lives on the card. A USB-drive session owns the card: no hot-plug then.
#include <dfs_fs.h>
#include <drivers/mmcsd_core.h>
#include <finsh.h>
#include <rtdevice.h>
#include <rthw.h>
#include <rtthread.h>

#include <atomic>
#include <cstdio>
#include <cstring>

#include "bf0_hal.h"  // SDIO2 (hwp_sdmmc2) status / clock registers, HAL_RCC_GetHCLKFreq: card-health diagnostics
#include "bobo/log.h"
#include "bobo/mem.h"
#include "bobo/os.h"
#include "bobo/storage.h"
#include "sd_volume.h"
#include "sifli_hal.h"

using bobo::sdvol::Plan;

namespace bobo::fs {
namespace {

constexpr const char* kTag = "sd";
constexpr const char* kCardDev = "sd1";   // SDMMC2 = the TF card (block_dev.c: the whole card, offset 0)
constexpr const char* kViewDev = "sdvol";
constexpr int kDetectPin = 51;            // BSP_TF_DETECT_PIN (boards/sf32lb57-epd-gyd7n6/bsp_tf_card.h)

std::atomic<uint8_t> g_state{static_cast<uint8_t>(CardState::NoCard)};
const char* g_why = "not probed yet";
const char* g_mountedDev = nullptr;
Plan g_plan;
bool g_havePlan = false;
std::atomic<uint8_t> g_event{static_cast<uint8_t>(CardEvent::None)};
uint32_t g_vbrRefused = 0;
uint32_t g_cardSectors = 0;
struct rt_mmcsd_host* g_host = nullptr;

void setState(CardState s, const char* why) {
  g_state.store(static_cast<uint8_t>(s));
  g_why = why;
}

// ---- card health (11-25) ------------------------------------------------------------------------------------------
// v1936/v1937/v1939 boards: minutes after boot every TF transfer failed ("wait 17 completed timeout", "mmcsd request
// blocks error") until a reboot - sector 0 as well (sd-probe-ab.log), while the Wi-Fi module's SDIO host (SDMMC1, its
// own driver instance, mutex and event) went on working ("sdio req +1587 failed +0"). SDMMC2's status at each timeout
// (drv_sdio.c prints SR): 0x9011 / 0xB001 = CMD_BUSY + CMD_SENT without CMD_DONE, 0xB008 / 0x8008 = CMD_TIMEOUT - the
// card does not answer CMD17 at all. Not memory: the SDK's TF path has no heap allocation (drv_sdio's cache_buf_pool
// and block_dev's blk_cache_buf are static; a failing command never reaches the data phase), and the SRAM heap had
// 58 KB free then (after-ota-nomem.log). A card that ignores every command until it is initialised again has lost its
// state (power, or a transfer cut off half way) - nothing in the SDK sends CMD0/CMD12 after that, so it stays dead.
// The SDK-side candidate in code: rt_pm lowers the HCPU clock from the idle thread (pm.c _pm_frequency_scaling, also
// while a TF transfer waits for its completion event) and drv_sdio.c rt_sdio_freq_chg then stops and re-programs
// SDMMC2's clock with no check for a transfer in flight; only raising it (bf0_pm.c pm_scenario_start) holds
// rt_mmcsd_lock. This file now
//  - counts every sd1 transfer and its failures (the block device's read/write, whoever calls it: FatFs on the raw
//    card, the card view, the USB drive) and logs the first failure of a run with the state of the moment,
//  - counts the clock changes rt_pm applies and how many of them hit a TF transfer in flight,
//  - re-probes the card after kRecoverAfter failed transfers in a row (the hot-plug path: FAT unmounted, the SDK's
//    detector drops and re-initialises the card from CMD0, FAT mounted again; the UI gets Removed + Inserted) - what
//    the reboot did. At most kMaxRecoveries per boot, 30 s apart; `bobo_sd recover off` disables it.
constexpr uint32_t kRecoverAfter = 3;
constexpr uint32_t kMaxRecoveries = 5;
struct Health {
  std::atomic<uint32_t> ok{0};
  std::atomic<uint32_t> failed{0};
  std::atomic<uint32_t> streak{0};
  std::atomic<uint32_t> inFlight{0};
  std::atomic<uint32_t> clockChanges{0};
  std::atomic<uint32_t> clockChangesSw{0};  // ... while a transfer of ours was in flight
  std::atomic<uint32_t> clockChangesHw{0};  // ... while SDMMC2 said CMD/DATA busy
  volatile uint32_t lastClockMs = 0;
  volatile uint32_t lastBusyClockMs = 0;
  volatile uint8_t lastClockMode = 0;
  uint32_t lastFailSector = 0;
  uint32_t lastFailMs = 0;
  uint32_t firstFailMs = 0;
  bool lastFailWrite = false;
  uint32_t recoveries = 0;
  uint32_t lastRecoveryMs = 0;
  uint32_t lastLogMs = 0;
} g_health;
bool g_recoverOn = true;
std::atomic<bool> g_forceRecover{false};
#ifndef RT_USING_DEVICE_OPS
decltype(rt_device::read) g_origRead = nullptr;
decltype(rt_device::write) g_origWrite = nullptr;
#endif

int detectLevel() { return static_cast<int>(rt_pin_read(kDetectPin)); }

// The Wi-Fi module's power-enable (PDN, PA9: wlan_radio_power.c reads it back the same way) - the other candidate:
// a module power-up's inrush on a rail the card shares. Sampled by the hot-plug worker (~1 s): power-ups counted.
#ifdef AIC8800_RTOS_WIRELESS_PWR_GPIO
constexpr int kWifiPdnPin = AIC8800_RTOS_WIRELESS_PWR_GPIO;
#else
constexpr int kWifiPdnPin = -1;
#endif
int g_wifiPdnLast = -1;
uint32_t g_wifiPowerUps = 0;
uint32_t g_wifiLastUpMs = 0;
int wifiPdn() { return kWifiPdnPin >= 0 ? static_cast<int>(rt_pin_read(kWifiPdnPin)) : -1; }
void sampleWifiPower() {
  const int now = wifiPdn();
  if (now == 1 && g_wifiPdnLast == 0) {
    ++g_wifiPowerUps;
    g_wifiLastUpMs = os::now_ms();
  }
  g_wifiPdnLast = now;
}

void logFailure(bool write, rt_off_t pos, rt_size_t n, rt_size_t got) {
  const uint32_t now = os::now_ms();
  // The first failure of a run, then at most one line every 10 s (each failed transfer already printed the SDK's 3-6).
  if (g_health.streak.load() > 1 && now - g_health.lastLogMs < 10000) return;
  g_health.lastLogMs = now;
  const uint32_t lastClock = g_health.lastClockMs, lastBusy = g_health.lastBusyClockMs;
#ifdef RT_USING_PM
  const unsigned runMode = rt_pm_run_mode_get();
#else
  const unsigned runMode = 0;
#endif
  BOBO_LOGW(kTag,
            "TF card: %s of %lu sector(s) at %lu failed (%lu/%lu done; %lu in a row, %lu failed / %lu ok since boot, "
            "up %lu s) | detect=%d hclk=%luMHz run_mode=%u io_clock=%lu sdmmc2 sr=0x%08lx clkcr=0x%08lx | clock "
            "changes %lu, during a TF transfer %lu (sw) %lu (hw), last %ld ms ago (mode %u), last busy one %ld ms ago | "
            "wifi_pdn=%d module power-ups %lu, last %ld ms ago | sram largest %u",
            write ? "write" : "read", static_cast<unsigned long>(n), static_cast<unsigned long>(pos),
            static_cast<unsigned long>(got), static_cast<unsigned long>(n),
            static_cast<unsigned long>(g_health.streak.load()), static_cast<unsigned long>(g_health.failed.load()),
            static_cast<unsigned long>(g_health.ok.load()), static_cast<unsigned long>(now / 1000), detectLevel(),
            static_cast<unsigned long>(HAL_RCC_GetHCLKFreq(CORE_ID_HCPU) / 1000000u), runMode,
            static_cast<unsigned long>(g_host ? g_host->io_cfg.clock : 0), static_cast<unsigned long>(SDIO2->SR),
            static_cast<unsigned long>(SDIO2->CLKCR), static_cast<unsigned long>(g_health.clockChanges.load()),
            static_cast<unsigned long>(g_health.clockChangesSw.load()),
            static_cast<unsigned long>(g_health.clockChangesHw.load()),
            lastClock ? static_cast<long>(now - lastClock) : -1L, static_cast<unsigned>(g_health.lastClockMode),
            lastBusy ? static_cast<long>(now - lastBusy) : -1L, wifiPdn(), static_cast<unsigned long>(g_wifiPowerUps),
            g_wifiLastUpMs ? static_cast<long>(now - g_wifiLastUpMs) : -1L,
            static_cast<unsigned>(bobo::mem::largest_free_block(bobo::mem::Internal)));
}

void noteTransfer(bool write, rt_off_t pos, rt_size_t n, rt_size_t got) {
  if (!n) return;
  if (got == n) {
    g_health.ok.fetch_add(1);
    if (g_health.streak.exchange(0) != 0)
      BOBO_LOGI(kTag, "TF card answers again (%s at sector %lu)", write ? "write" : "read",
                static_cast<unsigned long>(pos));
    return;
  }
  g_health.failed.fetch_add(1);
  if (g_health.streak.fetch_add(1) == 0) g_health.firstFailMs = os::now_ms();
  g_health.lastFailSector = static_cast<uint32_t>(pos);
  g_health.lastFailMs = os::now_ms();
  g_health.lastFailWrite = write;
  logFailure(write, pos, n, got);
}

#ifndef RT_USING_DEVICE_OPS
rt_size_t healthRead(rt_device_t dev, rt_off_t pos, void* buf, rt_size_t n) {
  g_health.inFlight.fetch_add(1);
  const rt_size_t r = g_origRead ? g_origRead(dev, pos, buf, n) : 0;
  g_health.inFlight.fetch_sub(1);
  noteTransfer(false, pos, n, r);
  return r;
}
rt_size_t healthWrite(rt_device_t dev, rt_off_t pos, const void* buf, rt_size_t n) {
  g_health.inFlight.fetch_add(1);
  const rt_size_t r = g_origWrite ? g_origWrite(dev, pos, buf, n) : 0;
  g_health.inFlight.fetch_sub(1);
  noteTransfer(true, pos, n, r);
  return r;
}
#endif

// The SDK's block device "sd1" (block_dev.c rt_mmcsd_read/write), counted. Installed on each mount plan: a re-probed
// card is a new device object.
void watchCardDevice(rt_device_t dev) {
#ifndef RT_USING_DEVICE_OPS
  if (!dev || dev->read == &healthRead) return;
  const rt_base_t level = rt_hw_interrupt_disable();
  g_origRead = dev->read;
  g_origWrite = dev->write;
  dev->read = &healthRead;
  dev->write = &healthWrite;
  rt_hw_interrupt_enable(level);
#else
  (void)dev;
#endif
}

#ifdef RT_USING_PM
// rt_pm calls every registered device's frequency_change after it changed the HCPU clock - from the idle thread for a
// lower clock (pm.c _pm_frequency_scaling, interrupts off), at once for a higher one (rt_pm_run_enter) - right after
// drv_sdio.c's rt_sdio_freq_chg re-clocked SDMMC1/2. Counted; "sw"/"hw": one of our transfers was in flight / SDMMC2
// still showed a command or data phase busy.
struct rt_device g_clockObserver;
int onClockChange(const struct rt_device*, uint8_t mode) {
  const uint32_t now = os::now_ms();
  g_health.clockChanges.fetch_add(1);
  g_health.lastClockMs = now ? now : 1;
  g_health.lastClockMode = mode;
  const bool sw = g_health.inFlight.load() != 0;
  const bool hw = (SDIO2->SR & (SD_SR_CMD_BUSY | SD_SR_DATA_BUSY)) != 0;
  if (sw) g_health.clockChangesSw.fetch_add(1);
  if (hw) g_health.clockChangesHw.fetch_add(1);
  if (sw || hw) g_health.lastBusyClockMs = now ? now : 1;
  return 0;
}
const struct rt_device_pm_ops kClockObserverOps = {nullptr, nullptr, &onClockChange};
void registerClockObserver() {
  memset(&g_clockObserver, 0, sizeof(g_clockObserver));
  rt_pm_device_register(&g_clockObserver, &kClockObserverOps);
}
#endif

void printHealth() {
  const uint32_t now = os::now_ms();
  const uint32_t lastClock = g_health.lastClockMs, lastBusy = g_health.lastBusyClockMs;
  rt_kprintf("BOBO_SD health: ok=%lu failed=%lu streak=%lu last_fail=%s@%lu (%ld ms ago) recoveries=%lu/%lu "
             "recover=%s | clock_changes=%lu during_tf_sw=%lu during_tf_hw=%lu last=%ld ms ago last_busy=%ld ms ago | "
             "wifi_pdn=%d module power-ups %lu, last %ld ms ago | "
             "detect=%d hclk=%luMHz io_clock=%lu sdmmc2 sr=0x%08lx clkcr=0x%08lx\n",
             static_cast<unsigned long>(g_health.ok.load()), static_cast<unsigned long>(g_health.failed.load()),
             static_cast<unsigned long>(g_health.streak.load()), g_health.lastFailWrite ? "write" : "read",
             static_cast<unsigned long>(g_health.lastFailSector),
             g_health.lastFailMs ? static_cast<long>(now - g_health.lastFailMs) : -1L,
             static_cast<unsigned long>(g_health.recoveries), static_cast<unsigned long>(kMaxRecoveries),
             g_recoverOn ? "on" : "off", static_cast<unsigned long>(g_health.clockChanges.load()),
             static_cast<unsigned long>(g_health.clockChangesSw.load()),
             static_cast<unsigned long>(g_health.clockChangesHw.load()),
             lastClock ? static_cast<long>(now - lastClock) : -1L, lastBusy ? static_cast<long>(now - lastBusy) : -1L,
             wifiPdn(), static_cast<unsigned long>(g_wifiPowerUps),
             g_wifiLastUpMs ? static_cast<long>(now - g_wifiLastUpMs) : -1L, detectLevel(), static_cast<unsigned long>(HAL_RCC_GetHCLKFreq(CORE_ID_HCPU) / 1000000u),
             static_cast<unsigned long>(g_host ? g_host->io_cfg.clock : 0), static_cast<unsigned long>(SDIO2->SR),
             static_cast<unsigned long>(SDIO2->CLKCR));
}

// ---- raw card reads (read-only) --------------------------------------------------------------------------------
// sd1 is registered STANDALONE: while the FAT holds it open a second rt_device_open() is refused (-EBUSY), but
// rt_device_read() works on an open device; so it is opened here only when nobody has it, and closed again.
struct Raw {
  rt_device_t dev = nullptr;
  bool opened = false;
  uint8_t* buf = nullptr;  // SRAM, 32-byte aligned for the SDMMC DMA
  uint32_t sectors = 0;
  bool begin() {
    dev = rt_device_find(kCardDev);
    if (!dev) return false;
    if (dev->ref_count == 0) {
      if (rt_device_open(dev, RT_DEVICE_OFLAG_RDWR) != RT_EOK) return false;
      opened = true;
    }
    struct rt_device_blk_geometry g = {};
    if (rt_device_control(dev, RT_DEVICE_CTRL_BLK_GETGEOME, &g) == RT_EOK) sectors = g.sector_count;
    buf = static_cast<uint8_t*>(rt_malloc_align(bobo::sdvol::kSector, 32));
    return buf != nullptr && sectors != 0;
  }
  ~Raw() {
    if (buf) rt_free_align(buf);
    if (opened) rt_device_close(dev);
  }
  static bool read(void* ctx, uint32_t lba, uint8_t* out) {
    auto* r = static_cast<Raw*>(ctx);
    if (!r->dev || !r->buf || lba >= r->sectors) return false;
    if (rt_device_read(r->dev, lba, r->buf, 1) != 1) return false;
    memcpy(out, r->buf, bobo::sdvol::kSector);
    return true;
  }
};

// ---- the card view ---------------------------------------------------------------------------------------------
struct View {
  struct rt_device dev;
  rt_device_t card = nullptr;
  Plan plan;
  bool registered = false;
  // Bounce mode: every transfer goes through an SRAM buffer aligned for the SDMMC DMA (used when the plan, read
  // that way, said FatFs mounts the card but FatFs's own mount - reading into its own buffers - refused it).
  bool bounce = false;
  uint8_t* buf = nullptr;
} g_view;
constexpr uint32_t kBounceSectors = 8;  // 4 KiB

rt_err_t viewInit(rt_device_t) { return RT_EOK; }
rt_err_t viewOpen(rt_device_t, rt_uint16_t) {
  rt_device_t c = rt_device_find(kCardDev);
  if (!c) return -RT_EIO;
  const rt_err_t r = rt_device_open(c, RT_DEVICE_OFLAG_RDWR);
  if (r == RT_EOK) g_view.card = c;
  return r;
}
rt_err_t viewClose(rt_device_t) {
  if (g_view.card) rt_device_close(g_view.card);
  g_view.card = nullptr;
  return RT_EOK;
}
bool inView(rt_off_t pos, rt_size_t n) {
  const uint32_t len = g_view.plan.sectors;
  return pos >= 0 && static_cast<uint32_t>(pos) < len && n <= len - static_cast<uint32_t>(pos);
}
rt_size_t viewRead(rt_device_t, rt_off_t pos, void* buf, rt_size_t n) {
  if (!g_view.card || !inView(pos, n)) return 0;
  rt_size_t r = 0;
  if (g_view.bounce && g_view.buf) {
    auto* out = static_cast<uint8_t*>(buf);
    while (r < n) {
      const rt_size_t k = n - r < kBounceSectors ? n - r : kBounceSectors;
      if (rt_device_read(g_view.card, g_view.plan.start + pos + r, g_view.buf, k) != k) break;
      memcpy(out + r * bobo::sdvol::kSector, g_view.buf, k * bobo::sdvol::kSector);
      r += k;
    }
  } else {
    r = rt_device_read(g_view.card, g_view.plan.start + pos, buf, n);
  }
  if (r == n && n && pos == 0) bobo::sdvol::patchBootSector(static_cast<uint8_t*>(buf), g_view.plan);
  return r;
}
rt_size_t viewWrite(rt_device_t, rt_off_t pos, const void* buf, rt_size_t n) {
  if (pos == 0) {  // the boot sector: FatFs never writes it on a mounted volume; refused (only f_mkfs would)
    ++g_vbrRefused;
    return 0;
  }
  if (!g_view.card || !inView(pos, n)) return 0;
  if (!g_view.bounce || !g_view.buf) return rt_device_write(g_view.card, g_view.plan.start + pos, buf, n);
  const auto* in = static_cast<const uint8_t*>(buf);
  rt_size_t w = 0;
  while (w < n) {
    const rt_size_t k = n - w < kBounceSectors ? n - w : kBounceSectors;
    memcpy(g_view.buf, in + w * bobo::sdvol::kSector, k * bobo::sdvol::kSector);
    if (rt_device_write(g_view.card, g_view.plan.start + pos + w, g_view.buf, k) != k) break;
    w += k;
  }
  return w;
}
rt_err_t viewControl(rt_device_t, int cmd, void* args) {
  if (!g_view.card) return -RT_EIO;
  if (cmd == RT_DEVICE_CTRL_BLK_GETGEOME) {
    auto* g = static_cast<struct rt_device_blk_geometry*>(args);
    const rt_err_t r = rt_device_control(g_view.card, cmd, g);
    if (r == RT_EOK) g->sector_count = g_view.plan.sectors;
    return r;
  }
  if (cmd == RT_DEVICE_CTRL_BLK_SYNC) return rt_device_control(g_view.card, cmd, args);
  return -RT_ENOSYS;  // erase / physical address: view-relative sector numbers, refused
}

bool ensureView() {
  if (g_view.registered) return true;
  memset(&g_view.dev, 0, sizeof(g_view.dev));
  g_view.dev.type = RT_Device_Class_Block;
  g_view.dev.init = viewInit;
  g_view.dev.open = viewOpen;
  g_view.dev.close = viewClose;
  g_view.dev.read = viewRead;
  g_view.dev.write = viewWrite;
  g_view.dev.control = viewControl;
  if (rt_device_register(&g_view.dev, kViewDev,
                         RT_DEVICE_FLAG_RDWR | RT_DEVICE_FLAG_REMOVABLE | RT_DEVICE_FLAG_STANDALONE) != RT_EOK)
    return false;
  g_view.registered = true;
  return true;
}

const char* modeName(Plan::Mode m) {
  switch (m) {
    case Plan::Native: return "native";
    case Plan::View: return "view";
    case Plan::NoFs: return "no-filesystem";
    default: return "io-error";
  }
}

void logPlan(const Plan& p, uint32_t ms) {
  if (p.mode == Plan::Native) {
    BOBO_LOGI(kTag, "TF card: %s %s at sector %lu (FatFs mounts it as is; plan %lu ms)", bobo::sdvol::fsName(p.fs),
              p.source, static_cast<unsigned long>(p.start), static_cast<unsigned long>(ms));
  } else if (p.mode == Plan::View) {
    BOBO_LOGW(kTag,
              "TF card: FatFs alone refuses it (%s); %s %s at sector %lu (%lu sectors) goes through the card view, "
              "boot-sector bytes 0x%02x normalised in RAM only (ESP32 SdFat: %s; plan %lu ms)",
              p.ffWhy ? p.ffWhy : "-", bobo::sdvol::fsName(p.fs), p.source, static_cast<unsigned long>(p.start),
              static_cast<unsigned long>(p.sectors), p.patches,
              p.sdfatFs != bobo::sdvol::Fs::None ? bobo::sdvol::fsName(p.sdfatFs) : (p.sdfatWhy ? p.sdfatWhy : "-"),
              static_cast<unsigned long>(ms));
  } else {
    BOBO_LOGE(kTag, "TF card present but %s: %s (FatFs: %s; ESP32 SdFat: %s) - not mounted, nothing written; "
              "console: bobo_sd probe", modeName(p.mode), p.why ? p.why : "-", p.ffWhy ? p.ffWhy : "-",
              p.sdfatWhy ? p.sdfatWhy : "-");
  }
}

}  // namespace

// fs.cpp mountSd(): the device to mount for `device` (the raw card, or the view), nullptr when nothing is readable
// (the state says why).
const char* chooseCardDevice(const char* device) {
  if (strcmp(device, kCardDev) != 0) return device;
  const uint32_t t0 = os::now_ms();
  Plan p;
  {
    Raw raw;
    if (!raw.begin()) {
      setState(CardState::IoError, "the card's block device cannot be opened");
      BOBO_LOGE(kTag, "TF card: %s cannot be opened for the mount plan", kCardDev);
      return nullptr;
    }
    // The SDK block device's private struct starts with the card (block_dev.c:56): its host is kept for hot-plug.
    if (!g_host && raw.dev->user_data) {
      auto* card = *static_cast<struct rt_mmcsd_card**>(raw.dev->user_data);
      if (card) g_host = card->host;
    }
    watchCardDevice(raw.dev);
    p = bobo::sdvol::plan(&Raw::read, &raw, raw.sectors);
    g_cardSectors = raw.sectors;
  }
  g_plan = p;
  g_havePlan = true;
  g_view.bounce = false;
  logPlan(p, os::now_ms() - t0);
  switch (p.mode) {
    case Plan::Native:
      return device;
    case Plan::View:
      g_view.plan = p;
      if (!ensureView()) {
        setState(CardState::IoError, "card view not registered");
        return nullptr;
      }
      return kViewDev;
    case Plan::NoFs:
      setState(CardState::Unreadable, p.why ? p.why : "no FAT/exFAT file system");
      return nullptr;
    default:
      setState(CardState::IoError, p.why ? p.why : "read error");
      return nullptr;
  }
}

// fs.cpp: dfs_mount() refused a volume the plan accepted - and the plan read the card through an aligned SRAM
// buffer, FatFs through its own buffers (the user's FAT32 card, 11-23: MBR entry 1 at 8192, f_mount 13). Once more
// through the view in bounce mode (every transfer through such a buffer). nullptr: nothing left to try.
const char* retryCardDevice() {
  if (!g_havePlan || g_view.bounce || (g_plan.mode != Plan::Native && g_plan.mode != Plan::View)) return nullptr;
  if (!g_view.buf) g_view.buf = static_cast<uint8_t*>(rt_malloc_align(kBounceSectors * bobo::sdvol::kSector, 32));
  if (!g_view.buf || !ensureView()) return nullptr;
  g_view.plan = g_plan;
  if (!g_view.plan.sectors && g_view.plan.start < g_cardSectors) g_view.plan.sectors = g_cardSectors - g_view.plan.start;
  if (!g_view.plan.sectors) return nullptr;
  g_view.bounce = true;
  BOBO_LOGW(kTag, "TF card: FatFs refused the %s volume the plan accepted; retrying through the card view with "
            "every transfer bounced through an aligned SRAM buffer", g_plan.mode == Plan::Native ? "raw" : "view");
  return kViewDev;
}

void noteCardMounted(const char* dev) {
  g_mountedDev = dev;
  setState(CardState::Mounted, nullptr);
}
void noteCardMountFailed() {
  g_mountedDev = nullptr;
  setState(CardState::Unreadable, "FatFs refused the volume (f_mount)");
}
void noteCardUnmounted() { g_mountedDev = nullptr; }
void noteNoCard(const char* why) {
  g_mountedDev = nullptr;
  setState(CardState::NoCard, why);
}

const char* cardStateName(CardState s) {
  switch (s) {
    case CardState::Mounted: return "mounted";
    case CardState::Unreadable: return "unreadable";
    case CardState::IoError: return "io-error";
    default: return "no-card";
  }
}

CardState cardState() { return static_cast<CardState>(g_state.load()); }
const char* cardStateWhy() { return g_why ? g_why : ""; }
CardEvent takeCardEvent() { return static_cast<CardEvent>(g_event.exchange(static_cast<uint8_t>(CardEvent::None))); }

bool cardDetected() { return rt_pin_read(kDetectPin) == PIN_LOW; }

// ---- hot-plug -----------------------------------------------------------------------------------------------------
namespace {
struct rt_semaphore g_hpSem;
std::atomic<uint32_t> g_edges{0};
rt_thread_t g_hpThread = nullptr;
bool g_known = false;  // card in, as last handled

void detectIrq(void*) {
  g_edges.fetch_add(1);
  rt_sem_release(&g_hpSem);
}

// The detect level after it has held for 3 reads 100 ms apart (contacts bounce on insertion), at most ~3 s.
bool debounced() {
  bool level = cardDetected();
  int same = 0;
  for (int i = 0; i < 30 && same < 3; ++i) {
    rt_thread_mdelay(100);
    const bool now = cardDetected();
    same = now == level ? same + 1 : 0;
    level = now;
  }
  return level;
}

bool waitDevice(bool present, uint32_t ms) {
  const uint32_t t0 = os::now_ms();
  while ((rt_device_find(kCardDev) != nullptr) != present) {
    if (os::now_ms() - t0 >= ms) return false;
    rt_thread_mdelay(20);
  }
  return true;
}

void unmountLocked(void*) { unmountSd(); }
struct MountCtx {
  bool ok;
};
void mountLocked(void* c) { static_cast<MountCtx*>(c)->ok = mountSd(kCardDev, 0); }

void post(CardEvent e) { g_event.store(static_cast<uint8_t>(e)); }

void handleRemoval() {
  const uint32_t t0 = os::now_ms();
  bobo::storage::sifli::withCardLock(&unmountLocked, nullptr);
  noteNoCard("card removed");
  if (g_host) mmcsd_change(g_host);  // card present in the host: the detector's removal path (sd1 unregistered)
  const bool gone = waitDevice(false, 2000);
  BOBO_LOGI(kTag, "TF card removed: FAT unmounted, %s %s (%lu ms)", kCardDev, gone ? "released" : "still registered",
            static_cast<unsigned long>(os::now_ms() - t0));
  post(CardEvent::Removed);
}

void handleInsertion() {
  const uint32_t t0 = os::now_ms();
  if (!rt_device_find(kCardDev)) {
    if (!g_host) {
      BOBO_LOGE(kTag, "TF card inserted but the card host was never seen: restart to read it");
      setState(CardState::IoError, "card host unknown (restart)");
      post(CardEvent::InsertedUnreadable);
      return;
    }
    for (int attempt = 0; attempt < 2 && !rt_device_find(kCardDev); ++attempt) {
      mmcsd_change(g_host);  // no card in the host: the detector probes it
      waitDevice(true, 3000);
    }
  }
  if (!rt_device_find(kCardDev)) {
    BOBO_LOGE(kTag, "TF card inserted but it did not answer the probe (%lu ms)",
              static_cast<unsigned long>(os::now_ms() - t0));
    setState(CardState::IoError, "the card did not answer");
    post(CardEvent::InsertedUnreadable);
    return;
  }
  MountCtx m{false};
  bobo::storage::sifli::withCardLock(&mountLocked, &m);
  BOBO_LOGI(kTag, "TF card inserted: %s (%lu ms)", m.ok ? "mounted" : "not mounted",
            static_cast<unsigned long>(os::now_ms() - t0));
  if (m.ok) bobo::storage::sifli::noteCardReplaced();
  post(m.ok ? CardEvent::Inserted : CardEvent::InsertedUnreadable);
}

// A card still in the slot that stopped answering (see "card health" above): the hot-plug path, as if it had been
// taken out and put back. On this worker, so it never runs inside a FatFs call.
void maybeRecover() {
  const bool forced = g_forceRecover.exchange(false);
  const uint32_t streak = g_health.streak.load();
  if (!forced && (!g_recoverOn || streak < kRecoverAfter)) return;
  const uint32_t now = os::now_ms();
  if (!forced && (g_health.recoveries >= kMaxRecoveries ||
                  (g_health.recoveries && now - g_health.lastRecoveryMs < 30000)))
    return;
  if (!g_host) {
    if (forced) BOBO_LOGE(kTag, "TF card re-probe: the card host was never seen");
    return;
  }
  ++g_health.recoveries;
  g_health.lastRecoveryMs = now;
  BOBO_LOGW(kTag,
            "TF card stopped answering (%lu failed transfers in a row since %lu s, last %s at sector %lu; "
            "%lu clock changes during a TF transfer): re-probing it as if re-inserted (%s, #%lu of %lu)",
            static_cast<unsigned long>(streak), static_cast<unsigned long>(g_health.firstFailMs / 1000),
            g_health.lastFailWrite ? "write" : "read", static_cast<unsigned long>(g_health.lastFailSector),
            static_cast<unsigned long>(g_health.clockChangesSw.load()), forced ? "console" : "automatic",
            static_cast<unsigned long>(g_health.recoveries), static_cast<unsigned long>(kMaxRecoveries));
  handleRemoval();
  g_health.streak.store(0);
  handleInsertion();
  BOBO_LOGI(kTag, "TF card re-probe done: %s, %lu ms", cardStateName(cardState()),
            static_cast<unsigned long>(os::now_ms() - now));
}

void hotplugWorker(void*) {
  for (;;) {
    rt_sem_take(&g_hpSem, rt_tick_from_millisecond(1000));
    sampleWifiPower();
    if (bobo::storage::sifli::usbDriveState() != bobo::storage::UsbDriveState::Unsupported) continue;
    g_edges.exchange(0);  // the IRQ only wakes this loop early; the debounced level decides
    const bool now = debounced();
    if (now == g_known) {
      if (now) maybeRecover();
      continue;
    }
    if (g_known) handleRemoval();
    if (now) handleInsertion();
    g_known = now;
  }
}
}  // namespace

// Board start-up, after mountSd(): the card-detect worker.
void startCardWatch() {
  if (g_hpThread) return;
  rt_sem_init(&g_hpSem, "sd_hp", 0, RT_IPC_FLAG_FIFO);
  rt_pin_mode(kDetectPin, PIN_MODE_INPUT);  // board_sd.c set the pad up (R56 pulls it to the unswitched 3.3 V)
  g_known = cardDetected() || rt_device_find(kCardDev) != nullptr;
  if (rt_pin_attach_irq(kDetectPin, PIN_IRQ_MODE_RISING_FALLING, detectIrq, nullptr) == RT_EOK)
    rt_pin_irq_enable(kDetectPin, PIN_IRQ_ENABLE);
  // 8 KiB: the mount plan keeps a few 512-byte sectors on the stack; FatFs's mount runs here too. The stack is in
  // PSRAM (SRAM budget: as an SRAM stack it took 8 KiB of the 256 KiB system heap and was 1 % used
  // between card events). No SDMMC transfer of this thread reaches its stack: Raw::read DMAs into its own SRAM
  // buffer and copies, the view's bounce buffer is SRAM, FatFs's mount reads into the window of its FATFS block
  // (rt_malloc, SRAM). An SRAM stack is the fallback when PSRAM is short.
  constexpr rt_uint32_t kHpStack = 8192;
  void* stack = bobo::mem::alloc(kHpStack, bobo::mem::Psram);
  auto* tcb = static_cast<rt_thread_t>(rt_malloc(sizeof(struct rt_thread)));
  if (stack && tcb && rt_thread_init(tcb, "sd_hp", hotplugWorker, nullptr, stack, kHpStack, 21, 10) == RT_EOK) {
    g_hpThread = tcb;
  } else {
    if (stack) bobo::mem::free(stack);
    if (tcb) rt_free(tcb);
    g_hpThread = rt_thread_create("sd_hp", hotplugWorker, nullptr, kHpStack, 21, 10);
  }
  if (g_hpThread) rt_thread_startup(g_hpThread);
  BOBO_LOGI(kTag, "TF hot-plug: detect PA%d level %d (card %s), host %s", kDetectPin,
            static_cast<int>(rt_pin_read(kDetectPin)), g_known ? "in" : "out", g_host ? "known" : "not seen yet");
}

}  // namespace bobo::fs

// app/net/wifi_sifli.cpp's --wrap=mmcsd_change sees every host the SDK probes: the TF card's host is kept so a card
// inserted after a start without one can be probed.
extern "C" void bobo_sd_note_host(struct rt_mmcsd_host* host) {
  if (host && !strcmp(host->name, "sd1")) bobo::fs::g_host = host;
}

// ---- console: bobo_sd [probe|status|mount] ------------------------------------------------------------------------
namespace {
void printable(char* out, const uint8_t* in, int n) {
  for (int i = 0; i < n; ++i) out[i] = in[i] >= 0x20 && in[i] < 0x7f ? static_cast<char>(in[i]) : '.';
  out[n] = 0;
}
uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t* p) {
  return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

void dumpBoot(const char* what, uint32_t lba, const uint8_t* s) {
  char oem[9], fs16[9], fs32[9];
  printable(oem, s + 3, 8);
  printable(fs16, s + 54, 8);
  printable(fs32, s + 82, 8);
  rt_kprintf("BOBO_SD %s @%lu: sig=%02x%02x jump=%02x %02x %02x oem=\"%s\" fstype16=\"%s\" fstype32=\"%s\" "
             "fatfs_check=%d\n",
             what, static_cast<unsigned long>(lba), s[510], s[511], s[0], s[1], s[2], oem, fs16, fs32,
             bobo::sdvol::ffCheckFs(s));
  if (!memcmp(s + 3, "EXFAT", 5)) {
    rt_kprintf("BOBO_SD   exfat: zeroed11_63=%s rev=0x%04x bps_shift=%u spc_shift=%u nfats=%u fat_ofs=%lu fat_len=%lu "
               "heap_ofs=%lu clusters=%lu root=%lu total=%lu%s\n",
               [&] { for (int i = 11; i < 64; ++i) if (s[i]) return "no"; return "yes"; }(), le16(s + 104), s[108],
               s[109], s[110], static_cast<unsigned long>(le32(s + 80)), static_cast<unsigned long>(le32(s + 84)),
               static_cast<unsigned long>(le32(s + 88)), static_cast<unsigned long>(le32(s + 92)),
               static_cast<unsigned long>(le32(s + 96)), static_cast<unsigned long>(le32(s + 72)),
               le32(s + 76) ? " (>32-bit)" : "");
  } else {
    rt_kprintf("BOBO_SD   bpb: bps=%u spc=%u rsvd=%u nfats=%u rootent=%u tot16=%u media=0x%02x fatsz16=%u tot32=%lu "
               "fatsz32=%lu fsver=0x%04x rootclus=%lu fsinfo=%u hidden=%lu\n",
               le16(s + 11), s[13], le16(s + 14), s[16], le16(s + 17), le16(s + 19), s[21], le16(s + 22),
               static_cast<unsigned long>(le32(s + 32)), static_cast<unsigned long>(le32(s + 36)), le16(s + 42),
               static_cast<unsigned long>(le32(s + 44)), le16(s + 48), static_cast<unsigned long>(le32(s + 28)));
  }
}

// Read-only: sector 0, the MBR entries, the boot sectors they point at (and LBA 1 for GPT), the decision. No file
// names, labels or contents are printed.
void probe() {
  using namespace bobo::fs;
  rt_kprintf("BOBO_SD state=%d (%s) why=\"%s\" mounted=%s detect_level=%d host=%s vbr_writes_refused=%lu\n",
             static_cast<int>(cardState()), cardStateName(cardState()), cardStateWhy(),
             g_mountedDev ? g_mountedDev : "-", static_cast<int>(rt_pin_read(kDetectPin)), g_host ? "known" : "unknown",
             static_cast<unsigned long>(g_vbrRefused));
  Raw raw;
  if (!raw.begin()) {
    rt_kprintf("BOBO_SD no readable %s block device (no card, or held by the USB drive)\n", kCardDev);
    return;
  }
  rt_kprintf("BOBO_SD card %lu sectors (%lu MiB)\n", static_cast<unsigned long>(raw.sectors),
             static_cast<unsigned long>(raw.sectors >> 11));
  uint8_t s0[512], v[512];
  if (!Raw::read(&raw, 0, s0)) {
    rt_kprintf("BOBO_SD sector 0: read error\n");
    return;
  }
  dumpBoot("sector0", 0, s0);
  for (int i = 0; i < 4; ++i) {
    const uint8_t* e = s0 + 446 + 16 * i;
    rt_kprintf("BOBO_SD mbr[%d] boot=0x%02x type=0x%02x start=%lu size=%lu\n", i + 1, e[0], e[4],
               static_cast<unsigned long>(le32(e + 8)), static_cast<unsigned long>(le32(e + 12)));
  }
  for (int i = 0; i < 4; ++i) {
    const uint32_t lba = le32(s0 + 446 + 16 * i + 8);
    if (!lba || lba >= raw.sectors) continue;
    char what[12];
    snprintf(what, sizeof(what), "mbr%d", i + 1);
    if (Raw::read(&raw, lba, v))
      dumpBoot(what, lba, v);
    else
      rt_kprintf("BOBO_SD %s @%lu: read error\n", what, static_cast<unsigned long>(lba));
  }
  // The card as the SDK set it up (block vs byte addressing) and one boot sector read three ways (aligned single
  // sector, second half of a two-sector read, a misaligned SRAM buffer): equal hashes = the read path is sound.
  if (g_host && g_host->card) {
    const struct rt_mmcsd_card* c = g_host->card;
    rt_kprintf("BOBO_SD host card: type=%u flags=0x%08lx sdhc=%d capacity_kb=%lu\n", static_cast<unsigned>(c->card_type),
               static_cast<unsigned long>(c->flags), (c->flags & CARD_FLAG_SDHC) ? 1 : 0,
               static_cast<unsigned long>(c->card_capacity));
  }
  const uint32_t lba1 = le32(s0 + 446 + 8);
  if (lba1 > 0 && lba1 < raw.sectors) {
    auto fnv = [](const uint8_t* p, size_t n) {
      uint32_t h = 2166136261u;
      for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619u;
      return h;
    };
    uint8_t* two = static_cast<uint8_t*>(rt_malloc_align(1024 + 64, 32));
    if (two) {
      uint32_t ha = 0, hb = 0, hc = 0;
      int oka = 0, okb = 0, okc = 0;
      if (rt_device_read(raw.dev, lba1, two, 1) == 1) { oka = 1; ha = fnv(two, 512); }
      if (rt_device_read(raw.dev, lba1 - 1, two, 2) == 2) { okb = 1; hb = fnv(two + 512, 512); }
      if (rt_device_read(raw.dev, lba1, two + 4, 1) == 1) { okc = 1; hc = fnv(two + 4, 512); }
      rt_kprintf("BOBO_SD read-path @%lu: single=%d:%08lx pair=%d:%08lx misaligned=%d:%08lx -> %s\n",
                 static_cast<unsigned long>(lba1), oka, static_cast<unsigned long>(ha), okb,
                 static_cast<unsigned long>(hb), okc, static_cast<unsigned long>(hc),
                 oka && okb && okc && ha == hb && hb == hc ? "consistent" : "INCONSISTENT");
      rt_free_align(two);
    }
  }
  if (s0[450] == 0xEE && Raw::read(&raw, 1, v)) {
    rt_kprintf("BOBO_SD gpt header \"%s\" entries_lba=%lu entries=%lu entry_size=%lu\n",
               memcmp(v, "EFI PART", 8) ? "missing" : "EFI PART", static_cast<unsigned long>(le32(v + 72)),
               static_cast<unsigned long>(le32(v + 80)), static_cast<unsigned long>(le32(v + 84)));
  }
  const Plan p = bobo::sdvol::plan(&Raw::read, &raw, raw.sectors);
  rt_kprintf("BOBO_SD fatfs(SDK R0.14, raw card): find=%d start=%lu -> %s\n", p.ffFmt,
             static_cast<unsigned long>(p.ffStart), p.ffWhy ? p.ffWhy : "mounts");
  rt_kprintf("BOBO_SD sdfat(2.3.1, ESP32, MBR entry 1): %s start=%lu%s%s\n", bobo::sdvol::fsName(p.sdfatFs),
             static_cast<unsigned long>(p.sdfatStart), p.sdfatWhy ? " - " : "", p.sdfatWhy ? p.sdfatWhy : "");
  rt_kprintf("BOBO_SD plan: %s %s %s start=%lu sectors=%lu patches=0x%02x%s%s\n", modeName(p.mode), p.source,
             bobo::sdvol::fsName(p.fs), static_cast<unsigned long>(p.start), static_cast<unsigned long>(p.sectors),
             p.patches, p.why ? " why=" : "", p.why ? p.why : "");
}

struct ProbeArgs {
  int what;  // 0 probe, 1 mount
};
}  // namespace

void bobo::fs::printCardProbe() { probe(); }

// USERFIX2 (12-03) TF bus layer below the block device (third_party/sifli-epd-platform/wlan/src/sd_tf_guard.c, behind
// the SDIO wrappers): block reads retried after a controller reset, 24 MHz for the session after 2 transfer errors
// within 60 s. Weak: a build without that group prints "not in this build".
extern "C" void bobo_sd_bus_print(void) __attribute__((weak));
extern "C" int bobo_sd_bus_set_slow(int slow) __attribute__((weak));

#ifdef RT_USING_PM
static int bobo_sd_clock_watch(void) {
  bobo::fs::registerClockObserver();
  return 0;
}
INIT_ENV_EXPORT(bobo_sd_clock_watch);  // next to drv_sdio.c's sdio_pm_device_register, before other threads allocate
#endif

static void bobo_sd(int argc, char** argv) {
  // 11-25 card health: counters, automatic re-probe on/off, a re-probe now (the hot-plug worker runs it within ~1 s).
  if (argc >= 2 && !strcmp(argv[1], "health")) {
    bobo::fs::printHealth();
    if (bobo_sd_bus_print) bobo_sd_bus_print();
    return;
  }
  // USERFIX2: the TF bus layer - clock, errors, retries; slow = the downshift now, fast = undo it (test aids).
  if (argc >= 2 && !strcmp(argv[1], "bus")) {
    if (!bobo_sd_bus_print || !bobo_sd_bus_set_slow) {
      rt_kprintf("BOBO_SD bus: not in this build\n");
      return;
    }
    if (argc >= 3 && (!strcmp(argv[2], "slow") || !strcmp(argv[2], "fast"))) {
      const int r = bobo_sd_bus_set_slow(!strcmp(argv[2], "slow") ? 1 : 0);
      if (r != 0) rt_kprintf("BOBO_SD bus %s: %s\n", argv[2], r == -1 ? "no TF data transfer seen yet" : "refused");
    }
    bobo_sd_bus_print();
    return;
  }
  if (argc >= 3 && !strcmp(argv[1], "recover")) {
    bobo::fs::g_recoverOn = strcmp(argv[2], "off") != 0;
    rt_kprintf("BOBO_SD recover=%s\n", bobo::fs::g_recoverOn ? "on" : "off");
    return;
  }
  if (argc >= 2 && !strcmp(argv[1], "reprobe")) {
    bobo::fs::g_forceRecover.store(true);
    rt_kprintf("BOBO_SD reprobe: requested (hot-plug worker)\n");
    return;
  }
  const bool mount = argc >= 2 && !strcmp(argv[1], "mount");
  const bool status = argc >= 2 && !strcmp(argv[1], "status");
  if (status) {
    rt_kprintf("BOBO_SD state=%d (%s) why=\"%s\" mounted=%s detect_level=%d\n",
               static_cast<int>(bobo::fs::cardState()), bobo::fs::cardStateName(bobo::fs::cardState()),
               bobo::fs::cardStateWhy(), bobo::fs::g_mountedDev ? bobo::fs::g_mountedDev : "-",
               static_cast<int>(rt_pin_read(bobo::fs::kDetectPin)));
    return;
  }
  static ProbeArgs args;
  args.what = mount ? 1 : 0;
  // Own thread: the plan keeps a few sectors on the stack (the shell thread has 4 KiB).
  rt_thread_t t = rt_thread_create(
      "sd_probe",
      [](void* p) {
        if (static_cast<ProbeArgs*>(p)->what == 1) {
          // Manual re-mount (only when nothing is mounted): the same path as an insertion.
          if (bobo::fs::mounted(bobo::fs::Volume::Sd)) {
            rt_kprintf("BOBO_SD mount: already mounted\n");
            return;
          }
          bobo::fs::MountCtx m{false};
          bobo::storage::sifli::withCardLock(&bobo::fs::mountLocked, &m);
          if (m.ok) bobo::storage::sifli::noteCardReplaced();
          bobo::fs::post(m.ok ? bobo::fs::CardEvent::Inserted : bobo::fs::CardEvent::InsertedUnreadable);
          rt_kprintf("BOBO_SD mount: %s\n", m.ok ? "mounted" : "not mounted");
        } else {
          probe();
        }
      },
      &args, 8192, 20, 10);
  if (t)
    rt_thread_startup(t);
  else
    rt_kprintf("BOBO_SD: no thread\n");
}
MSH_CMD_EXPORT(bobo_sd, TF card: probe (read-only boot sectors + mount plan) | status | mount | health | recover on|off | reprobe | bus [slow|fast]);
