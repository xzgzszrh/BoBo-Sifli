#!/usr/bin/env python
"""Builds the BoBo A/B slot image (what OTA writes into app0/app1) from a project-ab build.

Layout v3 (SF-M5): the image is ONE contiguous XIP region linked at slot A (0x12040000): vectors,
built-in resources (.bobo_res), code/rodata, data load images. The SDK bin step writes it as a
single main.bin (no .romN sections). One image runs from either slot (slot B through the MPI2
alias). Layout v2 (SF-M4: main:1 1 MiB + 0xFF gap + main:2 at 0x12140000) is no longer produced.

  python -I make_slot_image.py BUILD_DIR OUT.bin
"""
import os
import re
import sys
import zlib

SLOT_A, SLOT_SIZE = 0x12040000, 0x7C0000  # layout v2/v3 slots (SF-M4); v3 code region = whole slot

build, out = sys.argv[1], sys.argv[2]
main = os.path.join(build, "main.bin")
if os.path.isdir(main):
    raise SystemExit(f"{main} is a directory (ER_IROMn split): the link script still has a .romN section "
                     "- layout v3 expects one contiguous image")
img = open(main, "rb").read()
if len(img) > SLOT_SIZE:
    raise SystemExit(f"image {len(img)} B > slot {SLOT_SIZE} B")
sp, pc = int.from_bytes(img[0:4], "little"), int.from_bytes(img[4:8], "little")
if not (0x20000000 <= sp <= 0x20100000 and pc & 1 and SLOT_A <= pc < SLOT_A + SLOT_SIZE):
    raise SystemExit(f"vector table looks wrong: sp {sp:#x} pc {pc:#x}")
# Resource / code split from the map (for the report only).
res = ""
mp = os.path.join(build, "main.map")
if os.path.exists(mp):
    txt = open(mp, encoding="utf-8", errors="replace").read()
    sym = {m.group(2): int(m.group(1), 16) for m in
           re.finditer(r"^\s+0x([0-9a-f]{8,16})\s+(__bobo_res_start__|__bobo_res_end__|_etext)\b", txt, re.M)}
    if "__bobo_res_start__" in sym and "__bobo_res_end__" in sym:
        r = sym["__bobo_res_end__"] - sym["__bobo_res_start__"]
        res = (f", resources {r} B @ {sym['__bobo_res_start__']:#x}, code+data {len(img) - r} B, "
               f"code region free {SLOT_SIZE - len(img)} B")
# SF-M5: the image must carry the panel's own waveform BIN (the one the factory wave_table held),
# not the SDK's generic E0470A03 table (no GL16_FAST) that M3/M4 images picked up by accident.
wave = os.path.join(os.environ["SIFLI_PLATFORM"],
                    "src", "boards", "epd_e0470a03_57x", "waveform", "epd_waveform.bin")
w = open(wave, "rb").read()
at = img.find(w)
if not w or at < 0:
    raise SystemExit(f"the panel waveform {wave} is empty or not in the image")
res += f", panel waveform @ +{at:#x}"
open(out, "wb").write(img)
crc = zlib.crc32(img) & 0xFFFFFFFF
print(f"{out}: {len(img)} B ({len(img) / SLOT_SIZE * 100:.1f}% of the slot), crc32 {crc:08x}, "
      f"sp {sp:#x} pc {pc:#x}{res}")
open(out + ".crc32", "w").write(f"{len(img)} {crc:08x}\n")
