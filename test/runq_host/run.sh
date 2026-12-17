#!/usr/bin/env bash
# run.sh - host test of the core 3 turn-taking policy (runq.c).
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O2 -g -Wall -Wextra -Werror -Isrc/kernel -o "$T/test_runq" test/runq_host/test_runq.c src/kernel/runq.c
"$T/test_runq"
