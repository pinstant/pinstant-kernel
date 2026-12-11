#!/usr/bin/env bash
# run.sh - host test of virtual input devices (src/kernel/vinput.c, pure
# part, with the real gamepad.c behind the pad sink): keyboard merging,
# rate limit, owner limits, release on exit, revoke, player slots, and
# virtual pads giving the same events as USB pads. CC=clang on Windows.
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -DHOST -DVINPUT_HOST -Isrc/kernel -o "$T/test_vinput" test/vinput_host/test_vinput.c src/kernel/vinput.c src/kernel/gamepad.c
"$T/test_vinput"
# remote taps frame by frame through to program events (a lost release / merged taps)
${CC:-cc} -O1 -g -Wall -DHOST -DVINPUT_HOST -Isrc/kernel -o "$T/test_taps" test/vinput_host/test_taps.c src/kernel/vinput.c src/kernel/gamepad.c
"$T/test_taps"
