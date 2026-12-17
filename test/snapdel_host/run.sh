#!/usr/bin/env bash
# run.sh - host test of the background snapshot removal (src/kernel/snapdel.c)
# over FatFs on an in-memory card (FAT32 and exFAT). Needs a host C compiler
# (CC=clang on Windows).
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wno-unused-function -Isrc/kernel -o "$T/test_snapdel" \
    test/snapdel_host/test_snapdel.c src/kernel/snapdel.c src/fatfs/ff.c src/fatfs/ffunicode.c
"$T/test_snapdel"
