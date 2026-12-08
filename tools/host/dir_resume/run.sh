#!/bin/sh
# SF-USERFIX host test (U18): directory position/seekSet as hal/sifli/storage_backend.cpp implements them, driven the
# way BoBo阅读's library walk drives them.  wsl -d Ubuntu -- sh .../tools/host/dir_resume/run.sh
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
if [ -n "${OUT:-}" ]; then
  mkdir -- "$OUT"  # refuse to reuse caller-owned files
else
  OUT=$(mktemp -d)
  trap 'rm -rf -- "$OUT"' EXIT
fi
g++ -std=c++17 -O1 -Wall -o "$OUT/test_dir_resume" "$HERE/test_dir_resume.cpp"
"$OUT/test_dir_resume"
