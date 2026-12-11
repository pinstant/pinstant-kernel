#!/usr/bin/env bash
# Host test of the gamepad decoders + HID descriptor parser: test/gamepad/build.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
ZIG="${ZIG:-$HOME/tools/zig/zig}"
OUT="${OUT:-build/test_gamepad}"
mkdir -p "$OUT"
if [ -x "$ZIG" ]; then CC=("$ZIG" cc); elif command -v cc >/dev/null; then CC=(cc); else CC=(clang); fi
"${CC[@]}" -DHOST -O1 -g -Wall -Isrc/kernel test/gamepad/gamepad_test.c src/kernel/gamepad.c -o "$OUT/gamepad_test"
"$OUT/gamepad_test"
# Bluetooth pads reach the same call as USB ones (the "device used last" note is made there).
grep -q 'gamepad_report(hp\[dev\].slot' src/kernel/bt_chip.c || { echo 'bt_chip.c no longer feeds gamepad_report'; exit 1; }
