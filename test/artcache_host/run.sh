#!/usr/bin/env bash
# run.sh - host test of the screenshot kept as card art (src/kernel/artcache.c)
# over FatFs on an in-memory card. Needs a host C compiler (CC=clang on Windows).
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wno-unused-function -Isrc/kernel -D_CRT_SECURE_NO_WARNINGS -o "$T/test_artcache" \
    test/artcache_host/test_artcache.c src/kernel/artcache.c src/kernel/still.c src/lib/zstd.c \
    src/fatfs/ff.c src/fatfs/ffunicode.c
"$T/test_artcache"
