#!/usr/bin/env bash
# run.sh - host test of the SMP stage 2 primitives (spin.c, smpcall.c,
# chore.c): two threads as core 0 and core 1. CC=clang on Windows.
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
LIBS=""
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) ;; *) LIBS="-lpthread" ;; esac
${CC:-cc} -O2 -g -Wall -DHOST -DSPIN_CHECK -Isrc/kernel -o "$T/test_smp" test/smp_host/test_smp.c \
    src/kernel/spin.c src/kernel/smpcall.c src/kernel/chore.c $LIBS
"$T/test_smp"
