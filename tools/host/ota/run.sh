#!/bin/sh
# U-12 host test: hal/sifli/ota_src.h (slot write source rule, page bounce, vector-table check).
#   wsl -d Ubuntu -- sh .../tools/host/ota/run.sh
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
if [ -n "${OUT:-}" ]; then
  mkdir -- "$OUT"  # refuse to reuse caller-owned files
else
  OUT=$(mktemp -d)
  trap 'rm -rf -- "$OUT"' EXIT
fi
g++ -std=c++17 -O1 -Wall -Wextra -I"$REPO/hal/sifli" -I"$REPO/bootloader/include" -o "$OUT/test_ota_src" \
  "$HERE/test_ota_src.cpp"
"$OUT/test_ota_src"
