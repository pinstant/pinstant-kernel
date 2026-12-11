#!/usr/bin/env bash
# run.sh - host test of the OS media session (src/kernel/padmedia.c,
# docs/media-session.md). Needs a host C compiler (CC=clang on Windows).
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -Wextra -Wno-unused-parameter -Isrc/kernel -o "$T/padmedia_test" test/padmedia/padmedia_test.c src/kernel/padmedia.c
"$T/padmedia_test"
