#!/usr/bin/env bash
# run.sh - host test of the RNG warm-up and pool (src/kernel/rng.c).
#   test/rng_host/run.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -Wextra -DRNG_HOST -fsanitize=address,undefined -o "$T/t" test/rng_host/test_rng.c src/kernel/rng.c
"$T/t"
