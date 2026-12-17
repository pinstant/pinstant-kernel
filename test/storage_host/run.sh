#!/usr/bin/env bash
# Host test for the SD storage stack (WSL/Linux, gcc). Copies the sources it
# needs to a local temp dir (the share's CRLF/UNC paths upset some tools).
#   bash test/storage_host/run.sh            (from a local copy of the tree)
set -euo pipefail
SRC="${SRC:-$(cd "$(dirname "$0")/../.." && pwd)}"
W="${W:-/tmp/pin_storage_test}"
rm -rf "$W"; mkdir -p "$W/src/kernel" "$W/src/lib" "$W/src/fatfs" "$W/test/storage_host"
cp "$SRC"/src/kernel/{blkq.c,blkq.h,storage.c,storage.h,storage_int.h,games.c,games.h,pin_engine_choice.h,emmc2.h,loader.h,sdpart.c,sdpart.h,sdtest.c,sdtest.h} "$W/src/kernel/"
cp "$SRC"/src/lib/{json.c,json.h,sha256.c,sha256.h,tar.c,tar.h,zstddeclib.c,zstd.h,zstd_errors.h,stb_image.h,stb_image_impl.c} "$W/src/lib/"
cp "$SRC"/src/fatfs/* "$W/src/fatfs/"
cp "$SRC"/test/storage_host/{test_storage.c,mkpkg.py} "$W/test/storage_host/"
for f in $(find "$W" -type f \( -name '*.c' -o -name '*.h' -o -name '*.py' \)); do sed -i 's/\r$//' "$f"; done
cd "$W"
CF="-O1 -g -Wall -Wno-unused-function -DSTORAGE_HOST -fsanitize=address,undefined"
gcc $CF -o t test/storage_host/test_storage.c src/kernel/storage.c src/kernel/blkq.c src/kernel/sdpart.c src/kernel/sdtest.c src/kernel/games.c \
    src/lib/json.c src/lib/sha256.c src/lib/tar.c src/lib/zstddeclib.c src/lib/stb_image_impl.c \
    src/fatfs/ff.c src/fatfs/ffunicode.c
mkdir -p run && cp test/storage_host/mkpkg.py run/
[ -n "${QUAKE_PKG:-}" ] && cp "$QUAKE_PKG" run/quake.tar.zst
[ -n "${EXTRA_PKG:-}" ] && cp "$EXTRA_PKG" run/extra.tar.zst
./t run
