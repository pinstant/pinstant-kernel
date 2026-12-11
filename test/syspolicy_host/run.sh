#!/usr/bin/env bash
# run.sh - host test of the system-folder policy (src/kernel/syspolicy.h).
#   test/syspolicy_host/run.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -Wextra -fsanitize=address,undefined -o "$T/t" test/syspolicy_host/test_syspolicy.c
"$T/t"
