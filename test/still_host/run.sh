#!/usr/bin/env bash
# run.sh - host test of the suspended-game still (src/kernel/still.c): the
# file header rules and the downscale. Needs a host C compiler.
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -std=c11 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror \
    -Isrc/kernel -o "$T/test_still" test/still_host/test_still.c src/kernel/still.c
"$T/test_still"
