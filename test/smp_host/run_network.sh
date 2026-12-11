#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
FLAGS="-O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-omit-frame-pointer -DHOST -DSPIN_CHECK -DSMP_GUARD_HOST -Isrc/kernel -Isrc/net -Isrc/fatfs"
${CC:-cc} $FLAGS test/smp_host/test_fgwork.c src/kernel/fgwork.c src/kernel/smpcall.c src/kernel/spin.c -pthread -o "$T/fgwork"
"$T/fgwork"
${CC:-cc} $FLAGS test/smp_host/test_fs_network.c src/fatfs/ff.c src/fatfs/ffunicode.c src/kernel/spin.c -pthread -o "$T/fs"
"$T/fs"
CC=${CC:-cc} python3 test/smp_host/test_remote_work.py
python3 test/smp_host/test_build_cache.py
