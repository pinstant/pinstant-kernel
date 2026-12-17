#!/bin/sh
# Host test for the music visualiser tap (src/kernel/audio_viz.c).
# CC = any host C compiler (cc, clang, zig cc; on Windows "C:/Program Files/LLVM/bin/clang").
set -e
cd "$(dirname "$0")"
CC=${CC:-cc}
out=$(mktemp -d)
LIBM=-lm; case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) LIBM=; esac
"$CC" -O2 -Wall -Wextra -Werror -D_CRT_SECURE_NO_WARNINGS -I../../src/kernel test.c ../../src/kernel/audio_viz.c $LIBM -o "$out/audio_viz_test.exe"
"$out/audio_viz_test.exe"
rm -rf "$out"
