/*
 * BoBo A/B slot selection for the SF32LB57 second-stage bootloader (SF-M3).
 * Replaces the SDK's select_boot() (main.c, which erased the flash table
 * without rewriting it and had no rollback). The flash table is never
 * written here; the only state is the two-sector record in
 * include/bobo_bootsel.h. Called from boot_images_help() when BOBO_AB_BOOT
 * is defined; returns only when no slot can be started.
 *
 * Apache-2.0 (as the SDK bootloader it is built with).
 */
#include <rtconfig.h>
#include <board.h>
#include <stdio.h>
#include <string.h>
#include "register.h"
#include "../dfu/dfu.h"
#include "boot_flash.h"
#include "bobo_bootsel.h"
#define BOBO_WP_BOOTLOADER
#include "bobo_flash_wp.h"

#ifdef BOBO_AB_BOOT

void run_img(uint32_t dest);   /* secboot.c */

/* SF-M4: linked with -Wl,--wrap=HAL_FLASH_CLR_PROTECT (board/SConscript): the SDK flash init
 * must not switch off BoBo's block protection of ftab + bootloader (bobo_flash_wp.h). */
void __real_HAL_FLASH_CLR_PROTECT(FLASH_HandleTypeDef *hflash);
static uint32_t g_wp_init = 0;   /* calls << 16 | kept << 8 | SR1 seen at the main NOR's init */
void __wrap_HAL_FLASH_CLR_PROTECT(FLASH_HandleTypeDef *hflash)
{
    int keep = bobo_wp_keep(hflash);
    if (hflash && hflash->Instance == hwp_mpi2)
        g_wp_init = ((g_wp_init >> 16) + 1) << 16 | (uint32_t)keep << 8 | bobo_wp_read_reg(hflash, 0x05);
    if (!keep)
        __real_HAL_FLASH_CLR_PROTECT(hflash);
}

static uint32_t g_cyc_per_ms = 144000u;

/* Milliseconds since bobo_ab_boot() started (DWT cycle counter, HCLK). */
static uint32_t ab_ms(void)
{
    return DWT->CYCCNT / g_cyc_per_ms;
}

static int slot_vectors_ok(int slot)
{
    uint32_t v[2];
    g_flash_read(bobo_slot_addr(slot), (const int8_t *)v, sizeof(v));
    return bobo_slot_vectors_ok(v);
}

/* CRC-32 of a slot through its physical address (no alias is set yet). */
static uint32_t slot_crc(int slot, uint32_t len)
{
    static uint32_t buf[1024];
    uint32_t crc = 0, addr = bobo_slot_addr(slot);
    while (len)
    {
        uint32_t n = len > sizeof(buf) ? sizeof(buf) : len;
        g_flash_read(addr, (const int8_t *)buf, n);
        crc = bobo_crc32_update(crc, buf, n);
        addr += n;
        len -= n;
    }
    return crc;
}

/* Writes *r (seq + 1) into the sector that does not hold the newest record.
 * Returns the sector written, or -1. *newest is updated on success. */
static int bootsel_write(bobo_bootsel_t *r, int *newest)
{
    int target = (*newest < 0) ? 0 : 1 - *newest;
    uint32_t addr = BOBO_BOOTSEL_ADDR + (uint32_t)target * BOBO_BOOTSEL_SECTOR;
    uint8_t chk[sizeof(*r)];
    uint32_t t0 = ab_ms();

    r->seq += 1;
    r->crc32 = bobo_bootsel_crc(r);
    printf("BOBO-AB: write seq=%lu boot=%c st=%s/%s sector=%d\n", (unsigned long)r->seq, 'A' + r->boot,
           bobo_state_name(r->state[0]), bobo_state_name(r->state[1]), target);
    if (g_flash_erase(addr, BOBO_BOOTSEL_SECTOR) != 0)
        goto fail;
    g_flash_read(addr, (const int8_t *)chk, sizeof(chk));
    for (size_t i = 0; i < sizeof(chk); ++i)
        if (chk[i] != 0xFF)
            goto fail;
    if (g_flash_write(addr, (const int8_t *)r, sizeof(*r)) != (int)sizeof(*r))
        goto fail;
    g_flash_read(addr, (const int8_t *)chk, sizeof(chk));
    if (memcmp(chk, r, sizeof(*r)) != 0)
        goto fail;
    *newest = target;
    printf("BOBO-AB: write seq=%lu done %lu ms\n", (unsigned long)r->seq, (unsigned long)(ab_ms() - t0));
    return target;
fail:
    printf("BOBO-AB: write seq=%lu FAILED (sector %d)\n", (unsigned long)r->seq, target);
    return -1;
}

/* The independent watchdog: on the SF32LB57 HCPU only IWDT resets the chip
 * (the SDK's drv_wdt uses it too; WDT1 counts but its expiry does not reset -
 * measured on the board). Its clock measured ~28 kHz. */
static void trial_watchdog(int on)
{
    WDT_HandleTypeDef wdt;
    memset(&wdt, 0, sizeof(wdt));
    wdt.Instance = hwp_iwdt;
    if (on)
    {
        /* Reset (no interrupt stage) when the app does not confirm in time. */
        wdt.Init.Reload = 32768u * BOBO_PENDING_WDT_S;
        wdt.Init.Reload2 = 32768u;
        __HAL_WDT_INT(&wdt, 0);
        HAL_WDT_Init(&wdt);
    }
    else if (hwp_iwdt->WDT_SR & WDT_WDT_SR_WDT_ACTIVE)
    {
        __HAL_WDT_STOP(&wdt);
    }
}

static void start_slot(int slot, int trial)
{
    uint32_t phys = bobo_slot_addr(slot);
    trial_watchdog(trial);
    printf("BOBO-AB: start slot %c%s at %lu ms (SR1=%02x)\n", 'A' + slot, trial ? " (trial, watchdog on)" : "",
           (unsigned long)ab_ms(), bobo_wp_read_reg(boot_handle, 0x05));
    /* Slot B executes at slot A's addresses: MPI2 address alias over the
     * whole slot (offset 0 for slot A, as the SDK sets for in-place XIP). */
    HAL_FLASH_ALIAS_CFG(boot_handle, BOBO_SLOT_EXEC_ADDR, BOBO_SLOT_SIZE, phys - BOBO_SLOT_EXEC_ADDR);
    run_img(BOBO_SLOT_EXEC_ADDR);
}

void bobo_ab_boot(void)
{
    bobo_bootsel_t s[2], r;
    int newest, b, o, ok[2];

    uint32_t hz = HAL_RCC_GetHCLKFreq(CORE_ID_HCPU);
    if (hz >= 1000000u)
        g_cyc_per_ms = hz / 1000u;
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

    /* SF-M4: hardware protection of the bottom 256 KiB before any flash write, and the PMU
     * brown-out reset kept on (found enabled with trim 0; the threshold is left as it is - its
     * SF32LB57 mapping is not documented, see M4-STATUS). */
    {
        uint8_t nv = 0, sr1 = 0, sr2 = 0;
        uint32_t t0 = DWT->CYCCNT;
#ifdef BOBO_WP_OFF
        /* M4 comparison build only: no block protection (reset trials with / without it). */
        int w = 2;
        sr1 = bobo_wp_read_reg(boot_handle, 0x05);
        sr2 = bobo_wp_read_reg(boot_handle, 0x35);
#else
        int w = bobo_wp_ensure(boot_handle, &nv, &sr1, &sr2);
#endif
        uint32_t us = (DWT->CYCCNT - t0) / (g_cyc_per_ms / 1000u);
        hwp_pmuc->VRTC_CR |= PMUC_VRTC_CR_BOR_EN;
        printf("BOBO-AB: wp nv=%02x -> SR1=%02x SR2=%02x %s (%lu us) init=%06lx bor VRTC_CR=%08lx\n", nv, sr1, sr2,
               w == 0 ? "ok" : w == 2 ? "OFF(test build)" : w > 0 ? "NV-SET" : "FAILED", (unsigned long)us,
               (unsigned long)g_wp_init,
               (unsigned long)hwp_pmuc->VRTC_CR);
    }

    g_flash_read(BOBO_BOOTSEL_ADDR, (const int8_t *)&s[0], sizeof(s[0]));
    g_flash_read(BOBO_BOOTSEL_ADDR + BOBO_BOOTSEL_SECTOR, (const int8_t *)&s[1], sizeof(s[1]));
    newest = bobo_bootsel_pick(&s[0], &s[1], &r);
    if (newest < 0)
    {
        bobo_bootsel_default(&r);
        printf("BOBO-AB: no record, defaults (A valid)\n");
    }
    b = r.boot;
    o = 1 - b;
    ok[0] = slot_vectors_ok(0);
    ok[1] = slot_vectors_ok(1);
    printf("BOBO-AB: rec seq=%lu sector=%d boot=%c A=%s%s B=%s%s rollbacks=%lu\n", (unsigned long)r.seq, newest,
           'A' + b, bobo_state_name(r.state[0]), ok[0] ? "" : "(no vectors)", bobo_state_name(r.state[1]),
           ok[1] ? "" : "(no vectors)", (unsigned long)r.rollbacks);

    switch (r.state[b])
    {
    case BOBO_ST_NEW:
    {
        uint32_t t0 = ab_ms(), crc = 0;
        int good = ok[b] && r.len[b] && r.len[b] <= BOBO_SLOT_SIZE;
        if (good)
        {
            crc = slot_crc(b, r.len[b]);
            good = crc == r.crc[b];
        }
        printf("BOBO-AB: new image in %c: %lu B crc %08lx/%08lx %s (%lu ms)\n", 'A' + b, (unsigned long)r.len[b],
               (unsigned long)crc, (unsigned long)r.crc[b], good ? "ok" : "BAD", (unsigned long)(ab_ms() - t0));
        if (good)
        {
            r.state[b] = BOBO_ST_PENDING;
            r.flags = 0;
            if (bootsel_write(&r, &newest) >= 0)
                start_slot(b, 1);
            /* Could not record PENDING: starting it would make a crash loop
             * undetectable, so fall back to the old slot this time. */
            r.state[b] = BOBO_ST_NEW;
        }
        else
        {
            r.state[b] = BOBO_ST_INVALID;
            r.boot = o;
            r.flags = BOBO_FL_ROLLED_BACK | BOBO_FL_BAD_IMAGE;
            r.rollbacks++;
            bootsel_write(&r, &newest);
        }
        if (r.state[o] == BOBO_ST_VALID && ok[o])
            start_slot(o, 0);
        break;
    }
    case BOBO_ST_PENDING:
        printf("BOBO-AB: slot %c was not confirmed, rolling back to %c\n", 'A' + b, 'A' + o);
        r.state[b] = BOBO_ST_INVALID;
        r.boot = o;
        r.flags = BOBO_FL_ROLLED_BACK;
        r.rollbacks++;
        bootsel_write(&r, &newest);
        if (r.state[o] == BOBO_ST_VALID && ok[o])
            start_slot(o, 0);
        break;
    case BOBO_ST_VALID:
        if (ok[b])
            start_slot(b, 0);
        printf("BOBO-AB: slot %c is VALID but has no vector table\n", 'A' + b);
        if (r.state[o] == BOBO_ST_VALID && ok[o])
            start_slot(o, 0);
        break;
    default:
        if (r.state[o] == BOBO_ST_VALID && ok[o])
            start_slot(o, 0);
        break;
    }
    /* Last resort: any slot not known to be bad that has a vector table. */
    if (ok[b] && r.state[b] != BOBO_ST_INVALID)
        start_slot(b, 0);
    if (ok[o] && r.state[o] != BOBO_ST_INVALID)
        start_slot(o, 0);
    printf("BOBO-AB: no bootable slot; recover over USB with sftool (see README)\n");
}

#endif /* BOBO_AB_BOOT */
