#!/bin/sh
# SF-USERFIX host test of hal/sifli/sd_volume.cpp against the SiFli SDK's FatFs (compiled unchanged).
#   sh tools/host/sd_volume/run.sh    (from the repository root; SIFLI_SDK=<SDK directory>)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
SDK=${SIFLI_SDK:?set SIFLI_SDK to the pinned vendor SDK checkout}
ELM=$SDK/rtos/rtthread/components/dfs/filesystems/elmfat
if [ -n "${OUT:-}" ]; then
  mkdir -- "$OUT"  # refuse to reuse caller-owned files
else
  OUT=$(mktemp -d)
  trap 'rm -rf -- "$OUT"' EXIT
fi
mkdir "$OUT/elm"
# read-only copies of the SDK sources (LF), so nothing is built inside the SDK tree
for f in ff.c ff.h ffconf.h diskio.h ffunicode.c; do tr -d '\r' < "$ELM/$f" > "$OUT/elm/$f"; done
sha256sum "$ELM/ff.c" "$ELM/ffconf.h" | sed 's#  .*/#  #'
gcc -std=gnu11 -O1 -w -I"$HERE/stubs" -I"$OUT/elm" -c "$OUT/elm/ff.c" -o "$OUT/ff.o"
gcc -std=gnu11 -O1 -w -I"$HERE/stubs" -I"$OUT/elm" -c "$OUT/elm/ffunicode.c" -o "$OUT/ffunicode.o"
g++ -std=c++17 -O1 -Wall -Wextra -Wno-missing-field-initializers -I"$HERE/stubs" -I"$OUT/elm" -I"$REPO/hal/sifli" \
  -c "$REPO/hal/sifli/sd_volume.cpp" -o "$OUT/sd_volume.o"
g++ -std=c++17 -O1 -Wall -Wno-missing-field-initializers -I"$HERE/stubs" -I"$OUT/elm" -I"$REPO/hal/sifli" \
  -c "$HERE/test_sd_volume.cpp" -o "$OUT/test.o"
g++ -o "$OUT/test_sd_volume" "$OUT/test.o" "$OUT/sd_volume.o" "$OUT/ff.o" "$OUT/ffunicode.o"
"$OUT/test_sd_volume"
