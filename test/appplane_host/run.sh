#!/usr/bin/env bash
# run.sh - host test of the app plane set rules (src/kernel/appplane.c):
# what display_commit accepts and how planes are clipped and laid out.
# Needs a host C compiler (CC=clang on Windows).
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -Wextra -Isrc/kernel -o "$T/test_appplane" test/appplane_host/test_appplane.c src/kernel/appplane.c
"$T/test_appplane"
