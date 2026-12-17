#!/usr/bin/env bash
# run.sh - host test of Pinstant Duo's pure parts (duo.c, legacy_input routes).
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -Wextra -Werror -DDUO_HOST -Isrc/kernel -o "$T/test_duo" test/duo_host/test_duo.c \
    src/kernel/duo.c src/kernel/legacy_input.c
"$T/test_duo"
