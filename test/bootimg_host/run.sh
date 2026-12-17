#!/usr/bin/env bash
# Host test of src/kernel/bootimg.c (boot.img A/B): the real FatFs on a RAM
# disk as the system drive. WSL/Linux, gcc.
#   bash test/bootimg_host/run.sh            (from a local copy of the tree)
# Copies the sources to a local temp dir (the share's CRLF/UNC paths upset some tools).
set -euo pipefail
SRC="${SRC:-$(cd "$(dirname "$0")/../.." && pwd)}"
W="${W:-/tmp/pin_bootimg_test}"
rm -rf "$W"; mkdir -p "$W/src/kernel" "$W/src/lib" "$W/src/fatfs" "$W/test/bootimg_host"
cp "$SRC"/src/kernel/{bootimg.c,bootimg.h,blkq.c,blkq.h,storage.c,storage.h,storage_int.h,sdpart.c,sdpart.h,games.c,games.h,pin_engine_choice.h,emmc2.h,loader.h,sysboot.h,sysdrive.h,pin_abi.h} "$W/src/kernel/"
cp "$SRC"/src/lib/{json.c,json.h,sha256.c,sha256.h,tar.c,tar.h,zstddeclib.c,zstd.h,zstd_errors.h,stb_image.h,stb_image_impl.c,perfgov.h,bootcfg.h} "$W/src/lib/"
cp "$SRC"/src/fatfs/* "$W/src/fatfs/"
cp "$SRC"/test/bootimg_host/test_bootimg.c "$W/test/bootimg_host/"
for f in $(find "$W" -type f \( -name '*.c' -o -name '*.h' \)); do sed -i 's/\r$//' "$f"; done
cd "$W"
CF="-O1 -g -Wall -Wno-unused-function -DSTORAGE_HOST -DSYSUPDATE_HOST -DUSE_BOOTIMG=1 -fsanitize=address,undefined"
gcc $CF -o t test/bootimg_host/test_bootimg.c src/kernel/bootimg.c src/kernel/storage.c src/kernel/blkq.c src/kernel/sdpart.c src/kernel/games.c \
    src/lib/json.c src/lib/sha256.c src/lib/tar.c src/lib/zstddeclib.c src/lib/stb_image_impl.c \
    src/fatfs/ff.c src/fatfs/ffunicode.c
./t
