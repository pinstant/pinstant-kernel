#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT="${OUT:-build/test_view_lifetime}"
mkdir -p "$OUT"
CC="${CC:-clang}"
"$CC" -std=c11 -D_POSIX_C_SOURCE=200809L -DHOST -O1 -g -Wall -Wextra -Werror ${SANITIZE:-} -Isrc/net -Itest/view test/view/lifetime_test.c src/net/view.c src/net/jpegenc.c -pthread -o "$OUT/lifetime_test"
"$OUT/lifetime_test"
