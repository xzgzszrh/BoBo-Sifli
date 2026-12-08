/*
 * BoBo flash write protection for the SF32LB57 NOR (SF-M4). Shared by the
 * patched second-stage bootloader and the application. Plain C.
 *
 * Status-register primitives with the standard SPI NOR opcodes
 * (05/35/15 read SR1/SR2/SR3, 06 write enable, 50 volatile-SR write enable,
 * 01 write SR1[+SR2], 31 write SR2). Every function issues flash commands on
 * the controller that also serves XIP, so the caller must run from RAM with
 * interrupts off (the bootloader runs from RAM; the app defines
 * BOBO_WP_RAMFUNC as a RAM section and takes the flash lock).
 */
#ifndef BOBO_FLASH_WP_H
#define BOBO_FLASH_WP_H

#include <stdbool.h>
#include <stdint.h>

#ifndef BOBO_WP_RAMFUNC
#define BOBO_WP_RAMFUNC
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Read a one-byte register (opcode 05 / 35 / 15 ...). */
static BOBO_WP_RAMFUNC __attribute__((noinline, unused)) uint8_t bobo_wp_read_reg(FLASH_HandleTypeDef *h, uint8_t op)
{
    HAL_FLASH_WRITE_DLEN(h, 1);
    HAL_FLASH_MANUAL_CMD(h, 0, 1, 0, 0, 0, 0, 0, 1);
    HAL_FLASH_SET_CMD(h, op, 0);
    return (uint8_t)(HAL_FLASH_READ32(h) & 0xFFu);
}

/* An instruction without address or data (06 / 50 / 04 ...). */
static BOBO_WP_RAMFUNC __attribute__((noinline, unused)) void bobo_wp_op(FLASH_HandleTypeDef *h, uint8_t op)
{
    HAL_FLASH_MANUAL_CMD(h, 0, 0, 0, 0, 0, 0, 0, 1);
    HAL_FLASH_SET_CMD(h, op, 0);
}

/* Write status register bytes with opcode `op` (01 with 1 or 2 bytes = SR1[+SR2],
 * 31 = SR2). vol != 0: volatile copy only (50h first, no WIP wait, no wear);
 * vol == 0: non-volatile (06h first, then wait for WIP to clear, up to ~max_polls reads).
 * Returns 0, or -1 when WIP never cleared. */
static BOBO_WP_RAMFUNC __attribute__((noinline, unused)) int bobo_wp_write_reg(FLASH_HandleTypeDef *h, uint8_t op,
        uint32_t value, int nbytes, int vol)
{
    uint32_t polls = 0;
    bobo_wp_op(h, vol ? 0x50 : 0x06);
    HAL_FLASH_WRITE_WORD(h, value);
    HAL_FLASH_WRITE_DLEN(h, (uint32_t)nbytes);
    HAL_FLASH_MANUAL_CMD(h, 1, 1, 0, 0, 0, 0, 0, 1);
    HAL_FLASH_SET_CMD(h, op, 0);
    if (vol)
        return 0;
    /* tW (status register write) is 5-15 ms typical / 30 ms max on the
     * common 128 Mbit parts; one RDSR here takes ~1 us. */
    while (bobo_wp_read_reg(h, 0x05) & 0x01u)
        if (++polls > 2000000u)
            return -1;
    return 0;
}

/*
 * BoBo's protection value (measured on the board's Puya PY25Q128HA, JEDEC 85 20 18,
 * SF-M4): SR1 = TB | BP0 = 0x24 -> lower 256 KiB (0x000000-0x03FFFF:
 * ftab, factory_cal, bootloader, spare) refuse program and erase. Same bit layout as the
 * GD/Winbond-style table: S2..S4 BP0..BP2, S5 TB, S6 SEC, S7 SRP0. BP0 alone = upper 256 KiB,
 * SEC|BP0 = upper 4 KiB (both measured). Kept in the NON-VOLATILE status register: a flash that
 * resets on its own (supply sag while the SoC still runs - seen in M3) reloads its volatile
 * copy from there and comes back protected; a volatile-only value would fall back to "open"
 * exactly then. The volatile copy (the one in force) is re-applied at every boot, see below.
 */
#define BOBO_WP_SR1_VALUE   0x24u
#define BOBO_WP_SR1_MASK    0xFCu   /* BP0..BP2, TB, SEC, SRP0 */

/* Who clears it (measured, M4-STATUS): the ROM writes the volatile SR1 = 0 at every boot (the
 * non-volatile value stays); the SDK's HAL_FLASH_Init() -> HAL_FLASH_CLR_PROTECT() and, in the
 * app, BSP_System_Config() -> HAL_FLASH_PreInit() -> HAL_FLASH_CLR_PROTECT() (a call inside
 * bf0_hal_mpi.o, so not reachable by --wrap) write the volatile SR1 = 0 again (50h + 01h).
 * sftool's RAM stub also clears only the volatile copy (the non-volatile 0x24 survives a USB
 * flash, measured), so USB recovery is unaffected.
 * Bootloader and app link with -Wl,--wrap=HAL_FLASH_CLR_PROTECT (skip the clear while BoBo's
 * protection is on, main NOR = MPI2 only) and the app also with -Wl,--wrap=HAL_FLASH_PreInit
 * (put the volatile protection back right after). */
static BOBO_WP_RAMFUNC __attribute__((noinline, unused)) int bobo_wp_is_main(FLASH_HandleTypeDef *h)
{
    return h != NULL && !h->isNand && h->Instance == hwp_mpi2;
}

static BOBO_WP_RAMFUNC __attribute__((noinline, unused)) int bobo_wp_on(FLASH_HandleTypeDef *h)
{
    return (bobo_wp_read_reg(h, 0x05) & BOBO_WP_SR1_MASK) == BOBO_WP_SR1_VALUE;
}

/* Returns 1 when the SDK's clear must be skipped. */
static BOBO_WP_RAMFUNC __attribute__((noinline, unused)) int bobo_wp_keep(FLASH_HandleTypeDef *h)
{
    return bobo_wp_is_main(h) && bobo_wp_on(h);
}

/* Volatile SR1 = BoBo's value (50h + 01h, no wear). */
static BOBO_WP_RAMFUNC __attribute__((noinline, unused)) void bobo_wp_set_volatile(FLASH_HandleTypeDef *h)
{
    bobo_wp_write_reg(h, 0x01, BOBO_WP_SR1_VALUE, 1, 1);
}

#ifdef BOBO_WP_BOOTLOADER
/* Bootloader, every boot, before any flash write (runs from RAM, nothing executes from the NOR).
 * A NOR software reset (66h 99h) reloads the volatile status registers from the non-volatile
 * ones: SR1 then shows the non-volatile protection (and becomes the active one); QE (SR2, which
 * is 0 in the non-volatile register on this board) is put back with the SDK's own QE switch,
 * exactly as at init. Only when the non-volatile value is not BoBo's (a new board, or after
 * `bobo_flash unprotect`) is it written - one non-volatile status write in the board's life.
 * Returns 0 (was set), 1 (written now), -1 (still not set). *nv_out = the non-volatile SR1 found. */
void nor_qspi_switch(FLASH_HandleTypeDef *hflash, bool en);
static __attribute__((noinline, unused)) int bobo_wp_ensure(FLASH_HandleTypeDef *h, uint8_t *nv_out,
        uint8_t *sr1_out, uint8_t *sr2_out)
{
    uint8_t nv;
    int r = 0;
    bobo_wp_op(h, 0x66);
    bobo_wp_op(h, 0x99);
    HAL_Delay_us(100);   /* tRST: 30 us max on the common parts */
    nv = bobo_wp_read_reg(h, 0x05);
    nor_qspi_switch(h, 1);
    if ((nv & BOBO_WP_SR1_MASK) != BOBO_WP_SR1_VALUE)
    {
        /* One byte with 01h: SR1 only (this part has 31h for SR2; QE stays as it is). */
        r = bobo_wp_write_reg(h, 0x01, BOBO_WP_SR1_VALUE, 1, 0) == 0 ? 1 : -1;
    }
    if (!bobo_wp_on(h))
    {
        bobo_wp_set_volatile(h);   /* at least for this boot */
        r = -1;
    }
    if (nv_out)
        *nv_out = nv;
    if (sr1_out)
        *sr1_out = bobo_wp_read_reg(h, 0x05);
    if (sr2_out)
        *sr2_out = bobo_wp_read_reg(h, 0x35);
    return r;
}
#endif /* BOBO_WP_BOOTLOADER */

#ifdef __cplusplus
}
#endif

#endif /* BOBO_FLASH_WP_H */
