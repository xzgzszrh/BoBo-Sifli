#!/usr/bin/env python
"""SF32LB57 flash table (struct sec_configuration, SDK middleware/dfu/dfu.h) tools for the
BoBo A/B layout (project-ab/sf32lb57-epd-gyd7n6_hcpu/ptab.json).

  python -I ab_ftab.py dump  FTAB.bin
  python -I ab_ftab.py make  IN_FTAB.bin OUT_FTAB.bin
      Takes the ftab the SDK generated for project-ab's ptab.json and makes it the static A/B
      table: IMG_HCPU = app0 {0x12040000, 0x7C0000, xip 0x12040000}, IMG_HCPU2 = app1
      {0x12800000, 0x7C0000, xip 0x12040000}; both image lengths = the whole slot (the
      bootloader's alias covers the whole slot); running_imgs[HCPU] = IMG_HCPU and never
      changes (the bootloader chooses the slot from otadata); imgs[IMG_BL].length = the whole
      64 KiB bootloader partition. Everything else is kept as generated. Refuses tables that
      do not look like the SDK's.
"""
import struct
import sys

MAGIC = 0x53454346
FTAB_OFF = 4
IMG_OFF = 0x1000
IMG_SIZE = 512
RUN_OFF = 0x2C00
BASE = 0x12000000
NAMES = {0: "SEC_CONFIG", 1: "FACTORY_CAL", 2: "IMG_LCPU", 3: "IMG_BL", 4: "IMG_HCPU", 5: "IMG_BOOT",
         6: "IMG_LCPU2", 7: "IMG_BCPU2", 8: "IMG_HCPU2", 9: "IMG_BOOT2", 10: "HCPU_EXT1", 11: "HCPU_EXT2",
         12: "LCPU_EXT1", 13: "LCPU_EXT2", 14: "RESERVED", 15: "SINGLE"}
CORES = ["LCPU", "BL", "HCPU", "BOOT"]
SLOT_A, SLOT_B, SLOT_SIZE = 0x12040000, 0x12800000, 0x7C0000  # layout v2 (SF-M4)


def entry(b, i):
    return struct.unpack_from("<4I", b, FTAB_OFF + 16 * i)


def img_len(b, flash_id):
    return struct.unpack_from("<I", b, IMG_OFF + IMG_SIZE * (flash_id - 2))[0]


def dump(b):
    out = [f"magic {struct.unpack_from('<I', b, 0)[0]:#010x} size {len(b)}"]
    for i in range(16):
        base, size, xip, flags = entry(b, i)
        if base == 0xFFFFFFFF and size == 0xFFFFFFFF:
            continue
        ln = img_len(b, i) if 2 <= i < 16 else None
        out.append(f"[{i:2}] {NAMES[i]:11} base {base:#010x} size {size:#010x} xip {xip:#010x} flags {flags:#x}"
                   + (f" img.length {ln:#010x}" if ln is not None else ""))
    for c in range(4):
        p = struct.unpack_from("<I", b, RUN_OFF + 4 * c)[0]
        tgt = ""
        if p != 0xFFFFFFFF and p >= BASE + IMG_OFF:
            fid = (p - BASE - IMG_OFF) // IMG_SIZE + 2
            tgt = f" -> imgs[{NAMES.get(fid, fid)}]"
        out.append(f"running_imgs[{CORES[c]}] = {p:#010x}{tgt}")
    return "\n".join(out)


def make(b):
    b = bytearray(b)
    if struct.unpack_from("<I", b, 0)[0] != MAGIC or len(b) < RUN_OFF + 16:
        raise SystemExit("not an SDK flash table")
    bl = entry(b, 3)
    if bl[0] != 0x12010000:
        raise SystemExit(f"unexpected bootloader entry {bl}")
    struct.pack_into("<4I", b, FTAB_OFF + 16 * 4, SLOT_A, SLOT_SIZE, SLOT_A, 0)
    struct.pack_into("<4I", b, FTAB_OFF + 16 * 8, SLOT_B, SLOT_SIZE, SLOT_A, 0)
    for fid in (4, 8):
        o = IMG_OFF + IMG_SIZE * (fid - 2)
        struct.pack_into("<I", b, o, SLOT_SIZE)
    # The ROM copies imgs[IMG_BL].length bytes of the bootloader into its 64 KiB RAM window:
    # with the whole window here a later (USB) bootloader update never needs a new table.
    struct.pack_into("<I", b, IMG_OFF + IMG_SIZE * (3 - 2), 0x10000)
    struct.pack_into("<I", b, RUN_OFF + 4 * 2, BASE + IMG_OFF + IMG_SIZE * (4 - 2))
    return bytes(b)


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "dump":
        print(dump(open(sys.argv[2], "rb").read()))
    elif len(sys.argv) == 4 and sys.argv[1] == "make":
        data = make(open(sys.argv[2], "rb").read())
        open(sys.argv[3], "wb").write(data)
        print(dump(data))
    else:
        raise SystemExit(__doc__)
