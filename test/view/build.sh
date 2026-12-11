#!/usr/bin/env bash
# Host test of the browser viewer: test/view/build.sh
#   jpeg_test  - the JPEG encoder (decoded by PIL, PSNR checked)
#   view_test  - compositing, budget slices, credits, input messages
set -euo pipefail
cd "$(dirname "$0")/../.."
ZIG="${ZIG:-$HOME/tools/zig/zig}"
OUT="${OUT:-build/test_view}"
mkdir -p "$OUT"
if [ -x "$ZIG" ]; then CC=("$ZIG" cc); elif command -v cc >/dev/null; then CC=(cc); else CC=(clang); fi
FL=(-O2 -g -Wall -D_CRT_SECURE_NO_WARNINGS)
python tools/embed_view.py --check || { echo "src/net/view_page.h is stale: run tools/embed_view.py"; exit 1; }
"${CC[@]}" "${FL[@]}" -Isrc/net test/view/jpeg_test.c src/net/jpegenc.c -o "$OUT/jpeg_test"
"$OUT/jpeg_test" 75 "$OUT/q75.jpg"
python test/view/check.py "$OUT/q75.jpg"
python test/view/check_tables.py
"${CC[@]}" "${FL[@]}" -DHOST -Isrc/net -Itest/view test/view/view_test.c src/net/view.c src/net/jpegenc.c -o "$OUT/view_test"
"$OUT/view_test"
python test/view/check_view.py "$OUT/view_test.jpg"
