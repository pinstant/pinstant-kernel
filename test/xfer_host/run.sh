#!/usr/bin/env bash
# run.sh - host test of the transfer card (src/kernel/xfer.c, pure part):
# table, smoothed speed, merging, ended/failed cards, Do Not Disturb and muted
# apps, number formats; renders build/xfer_*.ppm. CC=clang on Windows.
set -euo pipefail
cd "$(dirname "$0")/../.."
mkdir -p build
LIBM=-lm; case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) LIBM= ;; esac   # (Windows clang: no libm)
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -Wextra -Wno-unused-parameter -DHOST -DXFER_HOST -DTOAST_HOST -Isrc/kernel \
    -o "$T/xfer_test" test/xfer_host/test_xfer.c src/kernel/xfer.c src/kernel/sysui_draw.c src/kernel/sysui_font.c \
    src/ui/ui_atlas.c $LIBM
"$T/xfer_test"
