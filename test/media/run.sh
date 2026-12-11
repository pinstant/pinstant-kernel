#!/usr/bin/env bash
# run.sh - host test of the OS media session (src/kernel/media.c,
# docs/media-session.md). Needs a host C compiler (CC=clang on Windows).
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -Wextra -Wno-unused-parameter -Isrc/kernel -o "$T/media_test" test/media/media_test.c src/kernel/media.c
"$T/media_test"

python test/media/test_resident_abi.py
