#!/bin/sh
# SF-INPUT host tests: the gyd7n6 key line decoder (hal/sifli/key_ladder.h), the lock gate (app/power_gate.h) and
# the edge gestures (app/edge_nav.h). C++17 and C++20, -Wall -Wextra -Werror.
#   sh tools/host/input/run.sh        (from the repository root; under WSL e.g. wsl -d Ubuntu -- sh /mnt/<drive>/<path to the repository>/tools/host/input/run.sh)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
if [ -n "${OUT:-}" ]; then
  mkdir -- "$OUT"  # refuse to reuse caller-owned files
else
  OUT=$(mktemp -d)
  trap 'rm -rf -- "$OUT"' EXIT
fi
for std in c++17 c++20; do
  for t in key_ladder power_gate edge_nav; do
    g++ -std=$std -O1 -Wall -Wextra -Werror -I"$REPO/hal/sifli" -I"$REPO/app" "$HERE/test_$t.cpp" -o "$OUT/$t-$std"
  done
done
rc=0
for t in key_ladder power_gate edge_nav; do
  echo "=== $t (c++17)"; "$OUT/$t-c++17" || rc=1
  echo "=== $t (c++20)"; "$OUT/$t-c++20" > "$OUT/$t-c++20.txt" 2>&1 && tail -n 1 "$OUT/$t-c++20.txt" || { cat "$OUT/$t-c++20.txt"; rc=1; }
done
exit $rc
