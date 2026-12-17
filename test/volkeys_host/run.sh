#!/usr/bin/env bash
# run.sh - host test of the volume keys (src/kernel/volkeys.c, pure part) and
# the stored master volume (os_settings.c). The mixer's per-program volume
# is in test/audio/filter_test.c (test_os_volume). CC=clang on Windows.
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -DHOST -DVOLKEYS_HOST -Isrc/kernel -o "$T/volkeys_test" \
    test/volkeys_host/test_volkeys.c src/kernel/volkeys.c src/kernel/os_settings.c src/lib/json.c
"$T/volkeys_test"
