#!/usr/bin/env bash
# run.sh - host test of the tryboot promotion policy (src/kernel/trypolicy.h).
#   test/trypolicy_host/run.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -Wextra -fsanitize=address,undefined -o "$T/t" test/trypolicy_host/test_trypolicy.c
"$T/t"
