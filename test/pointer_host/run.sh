#!/usr/bin/env bash
# run.sh - host test of the OS pointer service (src/kernel/pointer.c) with
# the HVS, input and loader stubbed. CC=clang on Windows.
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -DHOST -DPOINTER_HOST -DUSE_PADS=1 -Isrc/kernel -o "$T/test_pointer" \
    test/pointer_host/test_pointer.c src/kernel/pointer.c src/kernel/glassptr.c src/kernel/touchpad.c src/kernel/bt/bt_pads.c -lm
"$T/test_pointer"
