// bobo::storage's USB drive on SiFli (SF-BTUSB, 2026-11-22): the TF card as a USB mass-storage device - BoBo's own
// UsbDriveActivity drives it through bobo::storage::{begin,end}UsbDrive / usbDriveState / disconnectUsbDriveHost /
// usbDriveHostSuspended (and bobo::usb on snapshots that have it, which forwards here).
//
// Hardware: the SF32LB57's native USB device (MUSB, full speed, CherryUSB device + MSC class from the SDK,
// port/musb/usb_glue_sifli.c). On this board the USB-C goes to an on-board WCH hub (1A86:8091); one downstream port is
// the CH343 console (COM6, hub port 4), another is the SoC's USB, so the drive appears beside the console on the
// same cable (SiFli-EPD-Platform docs getting-started.md; its own TF card reader is src/services/usb_card_reader.c).
// VBUS detect: PA06 (USB_DET, high = cable), read by the worker, as the platform does (its MUSB port does not report
// every cable removal).
//
// Session (same order as ESP32's HalStorage + freeink::UsbMassStorage):
//   begin   under the storage lock: unmount the card's FAT (/sd), open the raw block device "sd1" (whole card,
//           block_dev.c registers it without a partition offset), hold a T0 power Constraint (the USB controller
//           needs its clock: no LIGHT/DEEP), start CherryUSB (soft-connect) and the worker thread.
//   worker  runs the SCSI data stage (usbd_msc_polling) whenever an endpoint completes, watches VBUS, does the soft
//           disconnect / deinit (so block I/O and teardown never overlap).
//   end     stop the worker (it deinitialises USB), close the block device, remount FAT on /sd, count a card change
//           (the host may have changed anything), drop the Constraint. The caller then reboots
//           (restartToHomeAfterStorageHandoff, app/btusb_sifli.cpp), as on ESP32.
// State: no session -> Unsupported; I/O error -> IoError; host sent START STOP UNIT (eject) -> Ejected; VBUS gone (or a
// USB disconnect) after the host had been connected -> Disconnected; configured -> Connected; else WaitingForHost.
// A bus reset (Windows re-enumerating) only drops back to WaitingForHost.
#include <rtdevice.h>
#include <rthw.h>
#include <rtthread.h>

#include <cstring>

#include "bf0_hal.h"
#include "usbd_core.h"
#include "usbd_msc.h"

#include "bobo/log.h"
#include "bobo/os.h"
#include "bobo/power.h"
#include "bobo/storage.h"
#include "sifli_hal.h"

extern "C" {
// Exported by the SDK's usbd_msc.c but not declared in its header (the platform declares them the same way).
void mass_storage_bulk_out(uint8_t busid, uint8_t ep, uint32_t nbytes);
void mass_storage_bulk_in(uint8_t busid, uint8_t ep, uint32_t nbytes);
}

namespace bobo::storage::sifli {
namespace {

constexpr const char* kTag = "USBMSC";
constexpr uint8_t kOutEp = 0x02;
constexpr uint8_t kInEp = 0x85;
constexpr int kVbusPin = 6;  // PA06 USB_DET (boards/sf32lb57-epd-gyd7n6/bsp_pinmux.c), high = VBUS present
constexpr const char* kBlockDevice = "sd1";  // SDMMC2 = the TF card (block_dev.c: whole card, offset 0)

// SiFli's VID 0x38F4 / PID 0xFFFF as the platform's reader; bcdDevice 1.00. No serial string (byte 16 = 0): Windows
// then tells removable readers apart by port, as for the platform's reader.
uint8_t g_deviceDesc[] = {USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0x00, 0x00, 0x00, 0x38f4, 0xffff, 0x0100, 0x01)};
const uint8_t g_configDesc[] = {
    USB_CONFIG_DESCRIPTOR_INIT(9 + MSC_DESCRIPTOR_LEN, 0x01, 0x01, USB_CONFIG_BUS_POWERED, 100),
    MSC_DESCRIPTOR_INIT(0x00, kOutEp, kInEp, 64, 0x02)};
const char* const g_strings[] = {"\x09\x04", "BoBo", "BoBo TF Card"};

const uint8_t* deviceDesc(uint8_t) { return g_deviceDesc; }
const uint8_t* configDesc(uint8_t) { return g_configDesc; }
const char* stringDesc(uint8_t, uint8_t index) {
  return index < sizeof(g_strings) / sizeof(g_strings[0]) ? g_strings[index] : nullptr;
}
struct usb_descriptor g_desc;
struct usbd_interface g_intf;
struct usbd_endpoint g_outEp;
struct usbd_endpoint g_inEp;

rt_device_t g_dev = nullptr;
uint32_t g_blocks = 0;
uint32_t g_blockSize = 0;

struct rt_semaphore g_wake;
struct rt_semaphore g_stopped;
rt_thread_t g_worker = nullptr;

volatile bool g_session = false;     // between begin and end
volatile bool g_usbUp = false;       // usbd_initialize done, not yet deinitialised
volatile bool g_configured = false;  // the host set a configuration (cleared by reset / disconnect / deinit)
volatile bool g_everConfigured = false;
volatile bool g_suspended = false;
volatile bool g_usbDisconnect = false;  // USBD_EVENT_DISCONNECTED
volatile bool g_vbusSeen = false;
volatile bool g_vbusLost = false;
volatile bool g_ioError = false;
volatile bool g_detachReq = false;
volatile bool g_stopReq = false;

// Session statistics (console bobo_usb stat).
struct Stats {
  uint32_t startMs, configuredMs, resets, suspends;
  uint32_t reads, writes;      // SCSI data chunks
  uint64_t readBytes, writtenBytes;
  uint64_t readUs, writeUs;    // time inside the SD block device
  uint32_t maxReadUs, maxWriteUs;
};
Stats g_stats;

void wake() {
  if (g_worker) rt_sem_release(&g_wake);
}

// USB interrupt context.
void onEvent(uint8_t, uint8_t event) {
  switch (event) {
    case USBD_EVENT_CONFIGURED:
      g_configured = true;
      g_everConfigured = true;
      g_suspended = false;
      if (!g_stats.configuredMs) g_stats.configuredMs = bobo::os::now_ms();
      break;
    case USBD_EVENT_RESET:
      g_configured = false;
      g_suspended = false;
      ++g_stats.resets;
      break;
    case USBD_EVENT_DISCONNECTED:
      g_configured = false;
      g_usbDisconnect = true;
      break;
    case USBD_EVENT_SUSPEND:
      g_suspended = true;
      ++g_stats.suspends;
      break;
    case USBD_EVENT_RESUME:
      g_suspended = false;
      break;
    case USBD_EVENT_DEINIT:
      g_configured = false;
      break;
    default:
      break;
  }
  wake();
}

void bulkOut(uint8_t busid, uint8_t ep, uint32_t nbytes) {
  mass_storage_bulk_out(busid, ep, nbytes);
  wake();
}
void bulkIn(uint8_t busid, uint8_t ep, uint32_t nbytes) {
  mass_storage_bulk_in(busid, ep, nbytes);
  wake();
}

bool vbus() { return rt_pin_read(kVbusPin) == PIN_HIGH; }

void worker(void*) {
  while (!g_stopReq) {
    rt_sem_take(&g_wake, rt_tick_from_millisecond(100));
    if (vbus())
      g_vbusSeen = true;
    else if (g_vbusSeen)
      g_vbusLost = true;
    if (g_detachReq && g_usbUp) {
      usbd_deinitialize(0);  // soft disconnect: SOFTCONN off, D+ released
      g_usbUp = false;
      BOBO_LOGI(kTag, "soft disconnect");
    }
    // The SCSI data stage the last endpoint completion asked for (no-op when none is pending).
    if (g_usbUp && !g_stopReq) usbd_msc_polling(0);
  }
  if (g_usbUp) {
    usbd_deinitialize(0);
    g_usbUp = false;
  }
  rt_sem_release(&g_stopped);
}

struct DetachResult {
  bool ok;
};

// Under the storage lock: FAT off the card, the raw block device open.
void detach(void* ctx) {
  auto* r = static_cast<DetachResult*>(ctx);
  r->ok = false;
  rt_device_t dev = rt_device_find(kBlockDevice);
  if (!dev) {
    BOBO_LOGE(kTag, "no %s block device (no card?)", kBlockDevice);
    return;
  }
  if (!bobo::fs::unmountSd()) return;
  if (rt_device_open(dev, RT_DEVICE_OFLAG_RDWR) != RT_EOK) {
    BOBO_LOGE(kTag, "cannot open %s", kBlockDevice);
    bobo::fs::mountSd(kBlockDevice, 1000);
    return;
  }
  struct rt_device_blk_geometry geo = {};
  if (rt_device_control(dev, RT_DEVICE_CTRL_BLK_GETGEOME, &geo) != RT_EOK || !geo.sector_count ||
      !geo.bytes_per_sector || CONFIG_USBDEV_MSC_MAX_BUFSIZE % geo.bytes_per_sector) {
    BOBO_LOGE(kTag, "%s geometry unusable (%lu x %lu)", kBlockDevice, static_cast<unsigned long>(geo.sector_count),
              static_cast<unsigned long>(geo.bytes_per_sector));
    rt_device_close(dev);
    bobo::fs::mountSd(kBlockDevice, 1000);
    return;
  }
  g_dev = dev;
  g_blocks = geo.sector_count;
  g_blockSize = geo.bytes_per_sector;
  r->ok = true;
}

void reattach(void*) {
  if (g_dev) {
    rt_device_close(g_dev);
    g_dev = nullptr;
  }
  if (!bobo::fs::mountSd(kBlockDevice, 1000)) BOBO_LOGE(kTag, "card not remounted after the USB session");
  noteCardReplaced();  // the host may have changed anything: the library rescans
}

// Time inside the SD block device: the DWT cycle counter (v1302's now_us() difference stepped back ~50 us once,
// which made the counters wrap). HCLK is 240 MHz while the session holds T0.
void startCycleCounter() {
  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}
uint32_t cyclesToUs(uint32_t cycles) {
  const uint32_t mhz = HAL_RCC_GetHCLKFreq(CORE_ID_DEFAULT) / 1000000u;
  return mhz ? cycles / mhz : 0;
}

int io(uint8_t bus, uint8_t lun, uint32_t sector, uint8_t* data, uint32_t len, bool write) {
  if (bus || lun || !g_dev || !g_blockSize || len % g_blockSize) return -1;
  const uint32_t n = len / g_blockSize;
  const uint32_t c0 = DWT->CYCCNT;
  const rt_size_t done = write ? rt_device_write(g_dev, sector, data, n) : rt_device_read(g_dev, sector, data, n);
  const uint32_t us = cyclesToUs(DWT->CYCCNT - c0);
  if (done != n) {
    g_ioError = true;
    BOBO_LOGE(kTag, "%s sector %lu x%lu failed (%lu)", write ? "write" : "read", static_cast<unsigned long>(sector),
              static_cast<unsigned long>(n), static_cast<unsigned long>(done));
    wake();
    return -1;
  }
  if (write) {
    ++g_stats.writes;
    g_stats.writtenBytes += len;
    g_stats.writeUs += us;
    if (us > g_stats.maxWriteUs) g_stats.maxWriteUs = us;
  } else {
    ++g_stats.reads;
    g_stats.readBytes += len;
    g_stats.readUs += us;
    if (us > g_stats.maxReadUs) g_stats.maxReadUs = us;
  }
  return 0;
}

}  // namespace

// SF-USERFIX (U16): the USB interrupt's own cost and the spacing of its calls during a session (--wrap=USBD_IRQHandler,
// project-ab/SConstruct). One interrupt per 64-byte bulk packet: at the full-speed ceiling (19 packets per 1 ms frame)
// they come every ~52 us; wider gaps with a short handler mean the host was waiting (NAKs, the hub's split
// transactions), a long handler means the CPU side is the limit.
struct IrqStats {
  uint32_t count, cycles, maxCycles, last;
  uint32_t gap[5];  // < 60 us, 60-100, 100-200, 200-1000, >= 1000
};
IrqStats g_irq;

}  // namespace bobo::storage::sifli

extern "C" void __real_USBD_IRQHandler(uint8_t busid);
extern "C" void __wrap_USBD_IRQHandler(uint8_t busid) {
  using namespace bobo::storage::sifli;
  if (!g_session) {
    __real_USBD_IRQHandler(busid);
    return;
  }
  const uint32_t c0 = DWT->CYCCNT;
  __real_USBD_IRQHandler(busid);
  const uint32_t c = DWT->CYCCNT - c0;
  ++g_irq.count;
  g_irq.cycles += c;
  if (c > g_irq.maxCycles) g_irq.maxCycles = c;
  if (g_irq.last) {
    const uint32_t us = cyclesToUs(c0 - g_irq.last);
    ++g_irq.gap[us < 60 ? 0 : us < 100 ? 1 : us < 200 ? 2 : us < 1000 ? 3 : 4];
  }
  g_irq.last = c0;
}

namespace bobo::storage::sifli {

bool usbDriveBegin() {
  if (g_session) return true;
  memset(&g_irq, 0, sizeof(g_irq));
  const uint32_t t0 = bobo::os::now_ms();
  DetachResult r{};
  withCardLock(&detach, &r);
  if (!r.ok) return false;

  memset(&g_stats, 0, sizeof(g_stats));
  g_stats.startMs = t0;
  startCycleCounter();
  g_configured = g_everConfigured = g_suspended = g_usbDisconnect = false;
  g_vbusSeen = vbus();
  g_vbusLost = g_ioError = g_detachReq = g_stopReq = false;
  bobo::power::sifli::hold(bobo::power::Tier::T0_Active, "usb-drive");

  rt_sem_init(&g_wake, "usbd_wk", 0, RT_IPC_FLAG_FIFO);
  rt_sem_init(&g_stopped, "usbd_st", 0, RT_IPC_FLAG_FIFO);
  // Above the UI loop (main, 10), below nothing time-critical: it only runs while the host moves data.
  g_worker = rt_thread_create("usb_drive", worker, nullptr, 3072, 9, 10);
  if (!g_worker) {
    BOBO_LOGE(kTag, "no worker thread");
    rt_sem_detach(&g_wake);
    rt_sem_detach(&g_stopped);
    bobo::power::sifli::drop(bobo::power::Tier::T0_Active, "usb-drive");
    withCardLock(&reattach, nullptr);
    return false;
  }

  g_desc = {};
  g_desc.device_descriptor_callback = deviceDesc;
  g_desc.config_descriptor_callback = configDesc;
  g_desc.string_descriptor_callback = stringDesc;
  g_deviceDesc[16] = 0;  // iSerialNumber: none (the SDK macro asks for string 3)
  usbd_desc_register(0, &g_desc);
  usbd_add_interface(0, usbd_msc_init_intf(0, &g_intf, kOutEp, kInEp));  // reads the capacity (usbd_msc_get_cap)
  // The class registered its own endpoint callbacks; these wrap them to wake the worker after each completion.
  g_outEp = {};
  g_outEp.ep_addr = kOutEp;
  g_outEp.ep_cb = bulkOut;
  g_inEp = {};
  g_inEp.ep_addr = kInEp;
  g_inEp.ep_cb = bulkIn;
  usbd_add_endpoint(0, &g_outEp);
  usbd_add_endpoint(0, &g_inEp);
  g_session = true;
  const int rc = usbd_initialize(0, static_cast<uintptr_t>(USBC_BASE), onEvent);
  if (rc != 0) {
    BOBO_LOGE(kTag, "usbd_initialize failed (%d)", rc);
    usbd_deinitialize(0);
    g_stopReq = true;
    rt_thread_startup(g_worker);
    rt_sem_take(&g_stopped, rt_tick_from_millisecond(2000));
    g_worker = nullptr;
    rt_sem_detach(&g_wake);
    rt_sem_detach(&g_stopped);
    g_session = false;
    bobo::power::sifli::drop(bobo::power::Tier::T0_Active, "usb-drive");
    withCardLock(&reattach, nullptr);
    return false;
  }
  g_usbUp = true;
  rt_thread_startup(g_worker);
  BOBO_LOGI(kTag, "card %s exported: %lu x %lu B (%lu MiB), buffer %u B, VBUS %d, %lu ms", kBlockDevice,
            static_cast<unsigned long>(g_blocks), static_cast<unsigned long>(g_blockSize),
            static_cast<unsigned long>(static_cast<uint64_t>(g_blocks) * g_blockSize >> 20),
            static_cast<unsigned>(CONFIG_USBDEV_MSC_MAX_BUFSIZE), g_vbusSeen ? 1 : 0,
            static_cast<unsigned long>(bobo::os::now_ms() - t0));
  return true;
}

bool usbDriveDisconnectHost() {
  if (!g_session) return false;
  g_detachReq = true;
  wake();
  return true;
}

void usbDriveEnd() {
  if (!g_session) return;
  const uint32_t t0 = bobo::os::now_ms();
  g_stopReq = true;
  wake();
  if (rt_sem_take(&g_stopped, rt_tick_from_millisecond(3000)) != RT_EOK) BOBO_LOGE(kTag, "worker did not stop");
  g_worker = nullptr;
  rt_sem_detach(&g_wake);
  rt_sem_detach(&g_stopped);
  withCardLock(&reattach, nullptr);
  g_session = false;
  bobo::power::sifli::drop(bobo::power::Tier::T0_Active, "usb-drive");
  BOBO_LOGI(kTag, "session ended after %lu ms (stop %lu ms): read %lu KiB in %lu chunks, wrote %lu KiB in %lu chunks",
            static_cast<unsigned long>(t0 - g_stats.startMs), static_cast<unsigned long>(bobo::os::now_ms() - t0),
            static_cast<unsigned long>(g_stats.readBytes >> 10), static_cast<unsigned long>(g_stats.reads),
            static_cast<unsigned long>(g_stats.writtenBytes >> 10), static_cast<unsigned long>(g_stats.writes));
}

UsbDriveState usbDriveState() {
  if (!g_session) return UsbDriveState::Unsupported;
  if (g_ioError) return UsbDriveState::IoError;
  if (usbd_msc_get_popup(0)) return UsbDriveState::Ejected;
  if (g_everConfigured && (g_vbusLost || g_usbDisconnect)) return UsbDriveState::Disconnected;
  if (g_configured && g_usbUp) return UsbDriveState::Connected;
  return UsbDriveState::WaitingForHost;
}

bool usbDriveHostSuspended() { return g_session && g_configured && g_suspended; }

void usbDrivePrintStats() {
  const Stats s = g_stats;
  rt_kprintf("BOBO_USB session=%d up=%d state=%d configured=%d(ever %d) suspended=%d vbus=%d(seen %d lost %d) "
             "io_error=%d popup=%d blocks=%lu bs=%lu buf=%u\n",
             g_session ? 1 : 0, g_usbUp ? 1 : 0, static_cast<int>(usbDriveState()), g_configured ? 1 : 0,
             g_everConfigured ? 1 : 0, g_suspended ? 1 : 0, vbus() ? 1 : 0, g_vbusSeen ? 1 : 0, g_vbusLost ? 1 : 0,
             g_ioError ? 1 : 0, g_session && usbd_msc_get_popup(0) ? 1 : 0, static_cast<unsigned long>(g_blocks),
             static_cast<unsigned long>(g_blockSize), static_cast<unsigned>(CONFIG_USBDEV_MSC_MAX_BUFSIZE));
  rt_kprintf("BOBO_USB start_to_configured_ms=%ld resets=%lu suspends=%lu reads=%lu read_kib=%lu read_sd_ms=%lu "
             "max_read_us=%lu writes=%lu write_kib=%lu write_sd_ms=%lu max_write_us=%lu\n",
             s.configuredMs ? static_cast<long>(s.configuredMs - s.startMs) : -1L, static_cast<unsigned long>(s.resets),
             static_cast<unsigned long>(s.suspends), static_cast<unsigned long>(s.reads),
             static_cast<unsigned long>(s.readBytes >> 10), static_cast<unsigned long>(s.readUs / 1000),
             static_cast<unsigned long>(s.maxReadUs), static_cast<unsigned long>(s.writes),
             static_cast<unsigned long>(s.writtenBytes >> 10), static_cast<unsigned long>(s.writeUs / 1000),
             static_cast<unsigned long>(s.maxWriteUs));
  // SF-USERFIX (U16, throughput): the MUSB's FIFO set-up as the hardware reports it, read through the flat per-endpoint
  // map at 0x100 (no INDEX register write: the USB interrupt uses INDEX). CONFIGDATA (EP0 +0x0F): bit 2 = dynamic FIFO
  // sizing; FIFOSIZE (EPn +0x0F): TX size log2 in bits 3..0, RX in 7..4. The SDK glue says the FIFOs are fixed
  // ("readonly"), so whether the bulk endpoints have room for two 64-byte packets (double buffering: the host's next
  // packet lands while the CPU drains the last one - without it every packet waits for the interrupt, and behind the
  // board's hub's transaction translator a NAK costs a whole split round trip) shows here.
  const IrqStats q = g_irq;
  rt_kprintf("BOBO_USB irq count=%lu avg_us=%lu max_us=%lu gaps <60:%lu 60-100:%lu 100-200:%lu 200-1000:%lu >=1000:%lu\n",
             static_cast<unsigned long>(q.count), static_cast<unsigned long>(q.count ? cyclesToUs(q.cycles / q.count) : 0),
             static_cast<unsigned long>(cyclesToUs(q.maxCycles)), static_cast<unsigned long>(q.gap[0]),
             static_cast<unsigned long>(q.gap[1]), static_cast<unsigned long>(q.gap[2]),
             static_cast<unsigned long>(q.gap[3]), static_cast<unsigned long>(q.gap[4]));
  if (!g_usbUp) return;  // the controller's clock is only on during a session
  const uint32_t b = static_cast<uint32_t>(USBC_BASE) + 0x100;
  auto r8 = [](uint32_t a) { return static_cast<unsigned>(*reinterpret_cast<volatile uint8_t*>(a)); };
  auto r16 = [](uint32_t a) { return static_cast<unsigned>(*reinterpret_cast<volatile uint16_t*>(a)); };
  rt_kprintf("BOBO_USB hw configdata=0x%02x fifosize ep2=0x%02x ep5=0x%02x rxmaxp ep2=0x%04x txmaxp ep5=0x%04x "
             "rxcsrh ep2=0x%02x txcsrh ep5=0x%02x\n",
             r8(b + 0x0F), r8(b + 0x10 * (kOutEp & 0x0F) + 0x0F), r8(b + 0x10 * (kInEp & 0x0F) + 0x0F),
             r16(b + 0x10 * (kOutEp & 0x0F) + 4), r16(b + 0x10 * (kInEp & 0x0F)), r8(b + 0x10 * (kOutEp & 0x0F) + 7),
             r8(b + 0x10 * (kInEp & 0x0F) + 3));
}

}  // namespace bobo::storage::sifli

// CherryUSB MSC media callbacks (C linkage; called from the worker thread through usbd_msc_polling, and the capacity
// once from usbd_msc_init_intf).
extern "C" void usbd_msc_get_cap(uint8_t bus, uint8_t lun, uint32_t* blockCount, uint32_t* blockSize) {
  using namespace bobo::storage::sifli;
  *blockCount = bus || lun ? 0 : g_blocks;
  *blockSize = bus || lun ? 0 : g_blockSize;
}
extern "C" int usbd_msc_sector_read(uint8_t bus, uint8_t lun, uint32_t sector, uint8_t* data, uint32_t len) {
  return bobo::storage::sifli::io(bus, lun, sector, data, len, false);
}
extern "C" int usbd_msc_sector_write(uint8_t bus, uint8_t lun, uint32_t sector, uint8_t* data, uint32_t len) {
  return bobo::storage::sifli::io(bus, lun, sector, data, len, true);
}
