#!/usr/bin/env bash
# run.sh - host test of the OS media session (src/kernel/media.c,
# docs/media-session.md). Needs a host C compiler (CC=clang on Windows).
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -Wextra -Wno-unused-parameter -Isrc/kernel -o "$T/media_test" test/media/media_test.c src/kernel/media.c src/kernel/os_settings.c src/lib/json.c
"$T/media_test"

if ! command -v python3 >/dev/null; then PYTHON=${PYTHON:-python}; fi
"${PYTHON:-python3}" test/media/test_resident_abi.py
