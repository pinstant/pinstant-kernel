#!/usr/bin/env bash
# run.sh - host test of the glass pointer (src/kernel/glassptr.c): renders it
# over light, dark and busy backgrounds and mid-swipe into OUT (default a
# temp dir; set OUT to keep the PNGs). CC=clang on Windows.
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT="${OUT:-$(mktemp -d)}"
mkdir -p "$OUT"
${CC:-cc} -O2 -g -Wall -Isrc/kernel -o "$OUT/test_glassptr" test/glassptr_host/test_glassptr.c src/kernel/glassptr.c
"$OUT/test_glassptr" "$OUT"
python test/glassptr_host/to_png.py "$OUT" || echo "(no Pillow: PPMs only)"
