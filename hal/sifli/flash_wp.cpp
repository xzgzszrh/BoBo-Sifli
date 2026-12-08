// SF-M4: NOR status register / write-protection probe and control for the
// BoBo A/B layout (CONFIG_BOBO_AB_LAYOUT only). Console:
//   bobo_flash info                 JEDEC ID, SR1/SR2/SR3, driver command table bits
//   bobo_flash sr <op> <hex> <n> v|nv   raw status register write (opcode 01/31/11, n bytes)
//   bobo_flash probe <addr>         program+erase test on one 4 KiB sector (must be a scratch sector)
#include <rtconfig.h>

#ifdef BOBO_AB_LAYOUT

#include <board.h>
#include <finsh.h>
#include <rthw.h>
#include <rtthread.h>

#include <cstdlib>
#include <cstring>

#include "drv_flash.h"

#define BOBO_WP_RAMFUNC __attribute__((section(".l1_ret_text_bobo_wp")))
#include "bobo_flash_wp.h"

namespace {

constexpr uint32_t kFlash = 0x12000000u;

struct Regs {
  uint8_t sr1, sr2, sr3;
};

// Everything between lock and unlock runs from RAM with interrupts off: the
// controller serves XIP for the running code.
BOBO_WP_RAMFUNC __attribute__((noinline)) Regs readRegsLocked(FLASH_HandleTypeDef* h) {
  Regs r;
  const rt_base_t lv = rt_hw_interrupt_disable();
  const bool dtr = h->buf_mode == 1;
  if (dtr) {
    HAL_FLASH_NOP_CMD(h);
    HAL_NOR_CFG_DTR(h, 0);
  }
  r.sr1 = bobo_wp_read_reg(h, 0x05);
  r.sr2 = bobo_wp_read_reg(h, 0x35);
  r.sr3 = bobo_wp_read_reg(h, 0x15);
  if (dtr) HAL_NOR_CFG_DTR(h, 1);
  rt_hw_interrupt_enable(lv);
  return r;
}

BOBO_WP_RAMFUNC __attribute__((noinline)) int writeRegLocked(FLASH_HandleTypeDef* h, uint8_t op, uint32_t v, int n,
                                                             int vol) {
  const rt_base_t lv = rt_hw_interrupt_disable();
  const bool dtr = h->buf_mode == 1;
  if (dtr) {
    HAL_FLASH_NOP_CMD(h);
    HAL_NOR_CFG_DTR(h, 0);
  }
  const int r = bobo_wp_write_reg(h, op, v, n, vol);
  if (dtr) HAL_NOR_CFG_DTR(h, 1);
  rt_hw_interrupt_enable(lv);
  return r;
}

FLASH_HandleTypeDef* handle() { return static_cast<FLASH_HandleTypeDef*>(rt_flash_get_handle_by_addr(kFlash)); }

}  // namespace

// The SDK's flash init (HAL_FLASH_Init, rt_hw_flash_init at INIT_BOARD) would write SR1 = 0 to
// the volatile status register: linked with -Wl,--wrap=HAL_FLASH_CLR_PROTECT (project-ab
// SConstruct) it keeps BoBo's block protection of the bottom 256 KiB (bobo_flash_wp.h).
extern "C" void __real_HAL_FLASH_CLR_PROTECT(FLASH_HandleTypeDef* hflash);
// What the wrappers saw (bobo_flash info): [0] CLR_PROTECT calls, [1] SR1 at the last one,
// [2] how many were skipped, [3] PreInit calls << 8 | protection put back.
extern "C" {
volatile uint32_t g_bobo_wp_dbg[4];
}
extern "C" BOBO_WP_RAMFUNC __attribute__((noinline)) void __wrap_HAL_FLASH_CLR_PROTECT(FLASH_HandleTypeDef* hflash) {
  const int keep = bobo_wp_keep(hflash);
  g_bobo_wp_dbg[0]++;
  if (bobo_wp_is_main(hflash)) g_bobo_wp_dbg[1] = bobo_wp_read_reg(hflash, 0x05);
  g_bobo_wp_dbg[2] += keep;
  if (!keep) __real_HAL_FLASH_CLR_PROTECT(hflash);
}

// BSP_System_Config() (OTP calibration read) calls HAL_FLASH_PreInit(), which calls
// HAL_FLASH_CLR_PROTECT() inside bf0_hal_mpi.o (not wrappable): put the protection back.
extern "C" HAL_StatusTypeDef __real_HAL_FLASH_PreInit(FLASH_HandleTypeDef* hflash);
extern "C" BOBO_WP_RAMFUNC __attribute__((noinline)) HAL_StatusTypeDef __wrap_HAL_FLASH_PreInit(FLASH_HandleTypeDef* hflash) {
  const bool main = bobo_wp_is_main(hflash);
  const bool was = main && bobo_wp_on(hflash);
  const HAL_StatusTypeDef r = __real_HAL_FLASH_PreInit(hflash);
  if (was && !bobo_wp_on(hflash)) bobo_wp_set_volatile(hflash);
  g_bobo_wp_dbg[3] = ((g_bobo_wp_dbg[3] >> 8) + 1) << 8 | (was ? 1u : 0u) << 1 | (main ? 1u : 0u);
  return r;
}

// For boot diagnostics (hal/sifli/ota.cpp): SR1 as the hardware sees it now.
extern "C" int bobo_flash_sr1(void);

namespace {

Regs readRegs() {
  rt_flash_lock(kFlash);
  const Regs r = readRegsLocked(handle());
  rt_flash_unlock(kFlash);
  return r;
}

void info() {
  FLASH_HandleTypeDef* h = handle();
  if (!h || !h->ctable) {
    rt_kprintf("bobo_flash: no handle\n");
    return;
  }
  const Regs r = readRegs();
  const auto* t = h->ctable;
  rt_kprintf("bobo_flash: id=%06x size=%lu mode=%d buf_mode(dtr)=%d dual=%d nand=%d\n",
             static_cast<unsigned>(rt_flash_read_id(kFlash) & 0xFFFFFF), static_cast<unsigned long>(h->size), h->Mode,
             h->buf_mode, h->dualFlash, h->isNand);
  rt_kprintf("bobo_flash: table manuf=%02x type=%02x dens=%02x prot_mask(ecc_sta_mask)=%02x qe=%02x "
             "WRSR=%02x WRSR2=%02x WVSR=%02x RDSR2=%02x RDSR3=%02x WRSR3=%02x\n",
             t->manuf_id, t->mem_type, t->dev_id, t->ecc_sta_mask, t->qe_mod_mask, t->cmd_cfg[SPI_FLASH_CMD_WRSR].cmd,
             t->cmd_cfg[SPI_FLASH_CMD_WRSR2].cmd, t->cmd_cfg[SPI_FLASH_CMD_WVSR].cmd, t->cmd_cfg[SPI_FLASH_CMD_RDSR2].cmd,
             t->cmd_cfg[SPI_FLASH_CMD_RDSR3].cmd, t->cmd_cfg[SPI_FLASH_CMD_WRSR3].cmd);
  rt_kprintf("bobo_flash: SR1=%02x SR2=%02x SR3=%02x | clr_protect calls=%lu (sr1 %02lx, skipped %lu) preinit=%lx\n",
             r.sr1, r.sr2, r.sr3, static_cast<unsigned long>(g_bobo_wp_dbg[0]), static_cast<unsigned long>(g_bobo_wp_dbg[1]),
             static_cast<unsigned long>(g_bobo_wp_dbg[2]), static_cast<unsigned long>(g_bobo_wp_dbg[3]));
  rt_kprintf("bobo_flash: PMUC CR=%08lx WER=%08lx WSR=%08lx WCR=%08lx VRTC_CR=%08lx BUCK_CR1=%08lx\n",
             static_cast<unsigned long>(hwp_pmuc->CR), static_cast<unsigned long>(hwp_pmuc->WER),
             static_cast<unsigned long>(hwp_pmuc->WSR), static_cast<unsigned long>(hwp_pmuc->WCR),
             static_cast<unsigned long>(hwp_pmuc->VRTC_CR), static_cast<unsigned long>(hwp_pmuc->BUCK_CR1));
  // Bottom area contents (non-FF bytes per 4 KiB sector 0x8000..0x1FFFF).
  for (uint32_t a = kFlash + 0x8000; a < kFlash + 0x10000; a += 0x1000) {
    SCB_InvalidateDCache_by_Addr(reinterpret_cast<void*>(a), 0x1000);
    const uint8_t* p = reinterpret_cast<const uint8_t*>(a);
    uint32_t nonff = 0;
    for (uint32_t i = 0; i < 0x1000; ++i) nonff += p[i] != 0xFF;
    rt_kprintf("bobo_flash: %08lx nonFF=%lu\n", static_cast<unsigned long>(a), static_cast<unsigned long>(nonff));
  }
}

// Program a pattern into a scratch sector, then erase it, reporting what really happened.
void probe(uint32_t addr) {
  alignas(4) static uint8_t pat[256];
  for (int i = 0; i < 256; ++i) pat[i] = static_cast<uint8_t>(i ^ 0x5A);
  const uint8_t* p = reinterpret_cast<const uint8_t*>(addr);
  auto count = [&](uint8_t v) {
    SCB_InvalidateDCache_by_Addr(const_cast<uint8_t*>(p), 0x1000);
    uint32_t n = 0;
    for (uint32_t i = 0; i < 0x1000; ++i) n += p[i] == v;
    return n;
  };
  rt_kprintf("bobo_flash: probe %08lx before: FF=%lu\n", static_cast<unsigned long>(addr),
             static_cast<unsigned long>(count(0xFF)));
  const int w = rt_flash_write(addr, pat, sizeof(pat));
  SCB_InvalidateDCache_by_Addr(const_cast<uint8_t*>(p), 0x1000);
  const bool wrote = memcmp(p, pat, sizeof(pat)) == 0;
  rt_kprintf("bobo_flash: probe write ret=%d -> pattern %s, FF=%lu\n", w, wrote ? "PRESENT" : "absent",
             static_cast<unsigned long>(count(0xFF)));
  const int e = rt_flash_erase(addr, 0x1000);
  rt_kprintf("bobo_flash: probe erase ret=%d -> FF=%lu\n", e, static_cast<unsigned long>(count(0xFF)));
}

void bobo_flash(int argc, char** argv) {
  const char* sub = argc > 1 ? argv[1] : "info";
  if (!strcmp(sub, "info")) {
    info();
  } else if (!strcmp(sub, "sr") && argc >= 6) {
    const uint8_t op = static_cast<uint8_t>(strtoul(argv[2], nullptr, 16));
    const uint32_t v = strtoul(argv[3], nullptr, 16);
    const int n = atoi(argv[4]);
    const int vol = !strcmp(argv[5], "v");
    if ((op != 0x01 && op != 0x31 && op != 0x11) || n < 1 || n > 2) {
      rt_kprintf("bobo_flash: refused\n");
      return;
    }
    rt_flash_lock(kFlash);
    const int r = writeRegLocked(handle(), op, v, n, vol);
    rt_flash_unlock(kFlash);
    const Regs g = readRegs();
    rt_kprintf("bobo_flash: wrote op=%02x val=%04lx n=%d %s ret=%d -> SR1=%02x SR2=%02x SR3=%02x\n", op,
               static_cast<unsigned long>(v), n, vol ? "volatile" : "NON-VOLATILE", r, g.sr1, g.sr2, g.sr3);
  } else if (!strcmp(sub, "probe") && argc >= 3) {
    const uint32_t a = strtoul(argv[2], nullptr, 16);
    // Scratch sectors only (layout v2): the unused gap below the bootloader and the spare 128 KiB
    // above it (both inside the protected bottom 256 KiB), or the unused settings/ble/coredump area.
    const bool ok = (a >= kFlash + 0xC000 && a < kFlash + 0x10000) || (a >= kFlash + 0x20000 && a < kFlash + 0x40000) ||
                    (a >= kFlash + 0xFC0000 && a < kFlash + 0xFF0000);
    if (!ok || (a & 0xFFF)) {
      rt_kprintf("bobo_flash: probe only in 0x1200C000-0x1200FFFF, 0x12020000-0x1203FFFF, 0x12FC0000-0x12FEFFFF\n");
      return;
    }
    probe(a);
  } else if (!strcmp(sub, "unprotect") || !strcmp(sub, "protect")) {
    // Non-volatile SR1: "unprotect" before a USB (sftool) bootloader update if sftool ever
    // cannot write the bottom area; the bootloader sets the protection again at the next boot.
    const uint32_t v = !strcmp(sub, "protect") ? BOBO_WP_SR1_VALUE : 0;
    rt_flash_lock(kFlash);
    const int r = writeRegLocked(handle(), 0x01, v, 1, 0);
    rt_flash_unlock(kFlash);
    const Regs g = readRegs();
    rt_kprintf("bobo_flash: %s ret=%d -> SR1=%02x SR2=%02x\n", sub, r, g.sr1, g.sr2);
  } else {
    rt_kprintf("usage: bobo_flash [info | protect | unprotect | sr <01|31|11> <hex> <1|2> <v|nv> | probe <addr>]\n");
  }
}
MSH_CMD_EXPORT(bobo_flash, NOR status register and write protection);

}  // namespace

extern "C" int bobo_flash_sr1(void) { return readRegs().sr1; }

#endif  // BOBO_AB_LAYOUT
