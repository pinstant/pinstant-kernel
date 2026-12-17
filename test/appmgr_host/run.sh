#!/usr/bin/env bash
# Host test for appmgr.c (Settings > Storage, rc7). WSL/Linux, gcc.
#   bash test/appmgr_host/run.sh
set -euo pipefail
SRC="${SRC:-$(cd "$(dirname "$0")/../.." && pwd)}"
W="${W:-/tmp/pin_appmgr_test}"
rm -rf "$W"; mkdir -p "$W/src/kernel" "$W/src/lib" "$W/src/fatfs" "$W/test/appmgr_host"
cp "$SRC"/src/kernel/{blkq.c,blkq.h,storage.c,sdpart.c,sdpart.h,storage.h,storage_int.h,games.c,games.h,pin_engine_choice.h,emmc2.h,loader.h,appmgr.c,appmgr.h,artcache.h,pin_abi.h,suspend.h,sysdrive.h} "$W/src/kernel/"
cp "$SRC"/src/lib/{json.c,json.h,sha256.c,sha256.h,tar.c,tar.h,zstddeclib.c,zstd.h,zstd_errors.h,stb_image.h,stb_image_impl.c} "$W/src/lib/"
cp "$SRC"/src/fatfs/* "$W/src/fatfs/"
cp "$SRC"/test/appmgr_host/test_appmgr.c "$W/test/appmgr_host/"
for f in $(find "$W" -type f \( -name '*.c' -o -name '*.h' \)); do sed -i 's/\r$//' "$f"; done
cd "$W"
CF="-O1 -g -Wall -Wno-unused-function -DSTORAGE_HOST -fsanitize=address,undefined"
gcc $CF -o t test/appmgr_host/test_appmgr.c src/kernel/appmgr.c src/kernel/storage.c src/kernel/blkq.c src/kernel/sdpart.c src/kernel/games.c \
    src/lib/json.c src/lib/sha256.c src/lib/tar.c src/lib/zstddeclib.c src/lib/stb_image_impl.c \
    src/fatfs/ff.c src/fatfs/ffunicode.c
mkdir -p run
./t run
