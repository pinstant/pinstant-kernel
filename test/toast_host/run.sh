#!/usr/bin/env bash
# run.sh - host test of toasts (src/kernel/toast.c, pure part): config,
# rate limit and merging, queue, slide geometry, Home / Guide deep links.
# Needs a host C compiler (CC=clang on Windows).
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -DTOAST_HOST -Isrc/kernel -o "$T/test_toast" test/toast_host/test_toast.c src/kernel/toast.c src/lib/json.c
"$T/test_toast"
