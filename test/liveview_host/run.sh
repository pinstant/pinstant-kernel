#!/usr/bin/env bash
# run.sh - host test of the kernel's last-frame keeping (src/kernel/liveview.c
# + still.c) with the real zstd and a folder standing in for the game card.
# Needs a host C compiler.
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
CC=${CC:-cc}
$CC -O1 -w -c src/lib/zstd.c -o "$T/zstd.o"
$CC -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror \
    -DLIVEVIEW_HOST -Isrc/kernel -Itest/liveview_host \
    -o "$T/test_liveview" test/liveview_host/test_liveview.c src/kernel/liveview.c src/kernel/still.c "$T/zstd.o"
"$T/test_liveview" "$T/card"
