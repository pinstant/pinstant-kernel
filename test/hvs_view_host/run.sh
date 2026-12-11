#!/usr/bin/env bash
# run.sh - host test of the HVS view set arithmetic (src/kernel/hvsview.c):
# the rectangle mapping, PPF/TPZ choice, line-buffer sizes and the exact
# display-list words. Needs a host C compiler.
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -std=c11 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror \
    -Isrc/kernel -o "$T/test_hvsview" test/hvs_view_host/test_hvsview.c src/kernel/hvsview.c
"$T/test_hvsview"
