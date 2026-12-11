#!/usr/bin/env bash
# run.sh - host test of the program event queue overflow policy
# (src/kernel/evq.c). Needs a host C compiler.
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -fsanitize=address,undefined -Isrc/kernel -o "$T/test_evq" test/evq_host/test_evq.c src/kernel/evq.c
"$T/test_evq"
