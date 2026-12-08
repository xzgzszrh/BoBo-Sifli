/*
 * BoBo A/B boot selection ("otadata") for the SiFli SF32LB57 port.
 * Shared by the patched second-stage bootloader (bootloader/board/bobo_ab.c)
 * and the application (bobo::ota, src/ota_sifli.cpp). Plain C, no OS calls.
 *
 * Layout v2 (SF-M4; M3 had otadata at 0x1200A000 and slot A at
 * 0x12020000):
 *   ftab        0x12000000  32 KiB  static, written once (ROM requirement)   } NOR block protection
 *   bootloader  0x12010000  64 KiB                                           } (status register
 *   (spare)     0x12020000 128 KiB  erased, unused                           }  TB+BP0 = lower 256 KiB,
 *                                                                               bobo_flash_wp.h)
 *   app0 (A)    0x12040000  7.75 MiB  linked / executed here
 *   app1 (B)    0x12800000  7.75 MiB  executed at 0x12040000 through the MPI2 address alias
 *   settings    0x12FC0000 128 KiB
 *   ble_store   0x12FE0000  16 KiB
 *   coredump    0x12FE4000  48 KiB
 *   otadata     0x12FF0000  64 KiB block of its own at the end of the flash, two 4 KiB sectors
 *                           used (one record each); nothing else is ever erased in this block
 *
 * Power-cut rule: a record is only ever written into the sector that does NOT
 * hold the newest valid record (erase, check blank, program, verify). A cut
 * while writing leaves that sector blank / torn / failing its CRC, and the
 * other sector still holds the previous valid record.
 *
 * Semantics follow ESP-IDF app rollback: NEW (written + verified, never run)
 * -> the bootloader starts it once as PENDING -> the app confirms it (VALID)
 * after a healthy start; a reset while PENDING (crash, watchdog, power cut)
 * makes the bootloader mark it INVALID and start the other slot.
 */
#ifndef BOBO_BOOTSEL_H
#define BOBO_BOOTSEL_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BOBO_FLASH_BASE        0x12000000u
#define BOBO_BOOTSEL_ADDR      0x12FF0000u
#define BOBO_BOOTSEL_SECTOR    0x1000u
#define BOBO_SLOT_A_ADDR       0x12040000u
#define BOBO_SLOT_B_ADDR       0x12800000u
#define BOBO_SLOT_SIZE         0x007C0000u
#define BOBO_SLOT_EXEC_ADDR    BOBO_SLOT_A_ADDR
/* Hardware write-protected (NOR status register block protection) bottom area:
 * ftab, factory_cal, bootloader and a spare 128 KiB. */
#define BOBO_WP_END            0x12040000u

/* Seconds a PENDING image may run before the hardware watchdog resets the
 * chip (the app stops the watchdog when it confirms itself). */
#define BOBO_PENDING_WDT_S     20u

#define BOBO_BOOTSEL_MAGIC     0x31534242u   /* "BBS1" */

enum { BOBO_SLOT_A = 0, BOBO_SLOT_B = 1 };

enum
{
    BOBO_ST_NEW = 1,      /* written and verified by the app, never started */
    BOBO_ST_PENDING = 2,  /* started once by the bootloader, not confirmed */
    BOBO_ST_VALID = 3,    /* confirmed by the app after a healthy start */
    BOBO_ST_INVALID = 4,  /* failed, or being rewritten */
    BOBO_ST_EMPTY = 0xFF, /* nothing known */
};

enum
{
    BOBO_FL_ROLLED_BACK = 1u << 0,  /* the bootloader fell back to `boot` */
    BOBO_FL_BAD_IMAGE = 1u << 1,    /* ... because the new image failed its check */
};

typedef struct
{
    uint32_t magic;     /* BOBO_BOOTSEL_MAGIC */
    uint32_t seq;       /* +1 per write; the valid record with the newest seq wins */
    uint8_t  boot;      /* slot to start */
    uint8_t  state[2];  /* BOBO_ST_* per slot */
    uint8_t  flags;     /* BOBO_FL_* */
    uint32_t len[2];    /* image bytes per slot (0 = unknown) */
    uint32_t crc[2];    /* CRC-32/IEEE of those bytes */
    uint32_t rollbacks; /* times the bootloader fell back */
    uint32_t crc32;     /* CRC-32/IEEE of the 32 bytes above */
} bobo_bootsel_t;

typedef char bobo_bootsel_size_check[(sizeof(bobo_bootsel_t) == 36) ? 1 : -1];

/* CRC-32/IEEE (zlib), nibble table: small and fast enough without a cache. */
static inline uint32_t bobo_crc32_update(uint32_t crc, const void *data, size_t len)
{
    static const uint32_t t[16] =
    {
        0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu, 0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
        0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu, 0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu,
    };
    const uint8_t *p = (const uint8_t *)data;
    crc = ~crc;
    while (len--)
    {
        crc ^= *p++;
        crc = (crc >> 4) ^ t[crc & 15u];
        crc = (crc >> 4) ^ t[crc & 15u];
    }
    return ~crc;
}

static inline uint32_t bobo_bootsel_crc(const bobo_bootsel_t *r)
{
    return bobo_crc32_update(0, r, offsetof(bobo_bootsel_t, crc32));
}

static inline int bobo_bootsel_ok(const bobo_bootsel_t *r)
{
    return r->magic == BOBO_BOOTSEL_MAGIC && r->boot <= BOBO_SLOT_B && r->crc32 == bobo_bootsel_crc(r);
}

static inline int bobo_seq_newer(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) > 0;
}

/* Picks the newest valid record of the two sectors (already read into s0/s1).
 * Returns the sector index (0/1) and copies it to *out, or -1 when neither is valid. */
static inline int bobo_bootsel_pick(const bobo_bootsel_t *s0, const bobo_bootsel_t *s1, bobo_bootsel_t *out)
{
    int v0 = bobo_bootsel_ok(s0), v1 = bobo_bootsel_ok(s1);
    int which = -1;
    if (v0 && v1)
        which = bobo_seq_newer(s1->seq, s0->seq) ? 1 : 0;
    else if (v0)
        which = 0;
    else if (v1)
        which = 1;
    if (which >= 0 && out)
        *out = which ? *s1 : *s0;
    return which;
}

/* The record a factory-fresh board (both sectors blank) behaves as: slot A, valid. */
static inline void bobo_bootsel_default(bobo_bootsel_t *r)
{
    uint8_t *p = (uint8_t *)r;
    for (size_t i = 0; i < sizeof(*r); ++i)
        p[i] = 0;
    r->magic = BOBO_BOOTSEL_MAGIC;
    r->seq = 0;
    r->boot = BOBO_SLOT_A;
    r->state[BOBO_SLOT_A] = BOBO_ST_VALID;
    r->state[BOBO_SLOT_B] = BOBO_ST_EMPTY;
    r->crc32 = bobo_bootsel_crc(r);
}

static inline uint32_t bobo_slot_addr(int slot)
{
    return slot ? BOBO_SLOT_B_ADDR : BOBO_SLOT_A_ADDR;
}

/* Cheap check of a slot through its physical address: the vector table
 * (initial SP in SRAM, reset handler a Thumb address inside the slot's
 * execution window). */
static inline int bobo_slot_vectors_ok(const volatile uint32_t *phys)
{
    uint32_t sp = phys[0], pc = phys[1];
    return sp >= 0x20000000u && sp <= 0x20100000u && (sp & 3u) == 0 && (pc & 1u) &&
           pc >= BOBO_SLOT_EXEC_ADDR && pc < BOBO_SLOT_EXEC_ADDR + BOBO_SLOT_SIZE;
}

static inline const char *bobo_state_name(uint8_t s)
{
    switch (s)
    {
    case BOBO_ST_NEW: return "NEW";
    case BOBO_ST_PENDING: return "PENDING";
    case BOBO_ST_VALID: return "VALID";
    case BOBO_ST_INVALID: return "INVALID";
    case BOBO_ST_EMPTY: return "EMPTY";
    default: return "?";
    }
}

#ifdef __cplusplus
}
#endif

#endif /* BOBO_BOOTSEL_H */
