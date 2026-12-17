#!/bin/sh
# run.sh - host test of the worker request queue (src/kernel/wreq.c).
# CFLAGS="-O1 -g -fsanitize=address,undefined" for the sanitizers.
set -eu
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
${CC:-cc} ${CFLAGS:--O2} -std=gnu11 -Wall -Wextra -Werror -pthread -Isrc/kernel \
    src/kernel/wreq.c test/wreq_host/test_wreq.c -o "$work/wreq-test"
"$work/wreq-test"
