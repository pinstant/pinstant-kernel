#!/usr/bin/env bash
# run.sh - host test of the glass under a guest window (docs/modal-apps.md "Window glass",
# src/kernel/sysui_glass.c sg_build_window / sg_keep / sg_fill_window):
# rounded corners, screen-exact sampling, Glass blur and Glass dim. Writes
# build/glass_window_*.ppm (the glass over a test screen). CC=clang on Windows.
set -euo pipefail
cd "$(dirname "$0")/../.."
mkdir -p build
${CC:-cc} -O1 -g -Wall -Wextra -Isrc/kernel -o build/test_glass_window test/glass_window/test_glass_window.c src/kernel/sysui_glass.c -lm
build/test_glass_window build
