#!/bin/sh
# SF-INPUT: render the edge-gesture hints (hint_preview.cpp) into $1 as PGM + PNG.
#   sh tools/host/input/hint_preview.sh <output directory>    (from the repository root; SNAP=<snapshot directory>)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
SNAP=${SNAP:?set SNAP to the exported firmware directory containing src and freeink-sdk}
OUT=${1:?provide a new output directory}
mkdir -- "$OUT"
g++ -std=c++17 -Wall -I"$REPO/app" -I"$SNAP/src" -I"$SNAP/freeink-sdk/libs/assets/Icons/include" \
  -DFREEINK_DEVICE_METALIO_EINK4PLUS=1 "$HERE/hint_preview.cpp" -o "$OUT/bobo_hint_preview"
"$OUT/bobo_hint_preview" "$OUT"
python3 - "$OUT" <<'EOF'
import sys, zlib, struct
out = sys.argv[1]
for name in ("hint-back", "hint-home"):
    data = open(f"{out}/{name}.pgm", "rb").read()
    parts = data.split(b"\n", 3)
    w, h = map(int, parts[1].split())
    px = parts[3]
    raw = b"".join(b"\x00" + px[y * w:(y + 1) * w] for y in range(h))
    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0)) + \
        chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b"")
    open(f"{out}/{name}.png", "wb").write(png)
    print("png", name, w, h)
EOF
