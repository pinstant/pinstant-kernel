#!/usr/bin/env bash
# run.sh - host test of the developer-mode rules (src/net/devmode.[ch]):
# migration of pre-developer-mode consoles, new consoles, the recovery key
# file and REMOTE_FORCE kernels.
#   test/devmode_host/run.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -Wextra -fsanitize=address,undefined -Isrc/net -o "$T/t" \
    test/devmode_host/test_devmode.c src/net/devmode.c
"$T/t"
