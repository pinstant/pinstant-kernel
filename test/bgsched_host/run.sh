#!/usr/bin/env bash
# run.sh - host test of the background-tick scheduler's budget and spare-time
# logic (src/kernel/bgsched.c, pure part). Needs a host C compiler (CC=clang on Windows).
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -DBGSCHED_HOST -Isrc/kernel -o "$T/test_bgsched" test/bgsched_host/test_bgsched.c src/kernel/bgsched.c
"$T/test_bgsched"
