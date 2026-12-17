#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -std=c11 -O2 -g -Wall -Wextra -fsanitize=address,undefined -fno-omit-frame-pointer -no-pie \
    -Isrc/kernel -o "$T/test" test/compositor_host/test.c test/compositor_host/surface.c src/kernel/{sysui_glass,scene,os_settings}.c src/lib/json.c -lm
"$T/test"
