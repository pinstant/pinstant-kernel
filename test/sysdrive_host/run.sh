#!/usr/bin/env bash
# run.sh - host test of the system drive write queue (src/kernel/sysdrive.c)
# against a mock USB key. Needs a host C compiler (cc / gcc / clang).
#   test/sysdrive_host/run.sh [seeds]
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
mkdir -p "$T/k" "$T/fatfs"
cp src/kernel/{sysdrive.c,sysdrive.h,usbmsc.h,storage.h,sdpart.c,sdpart.h,cardguard.h,storage_int.h,games.h} "$T/k/"
cp test/sysdrive_host/stub/{kernel.h,dbg.h} "$T/k/"
cp src/fatfs/ff.h src/fatfs/ffconf.h src/fatfs/diskio.h "$T/fatfs/"
cp test/sysdrive_host/test_wq.c "$T/"
CC=${CC:-cc}
$CC -O1 -g -Wall -Wno-unused-function -fsanitize=address,undefined -I"$T" -o "$T/test_wq" "$T/test_wq.c" "$T/k/sdpart.c"
for s in $(seq 1 "${1:-6}"); do "$T/test_wq" "$s" 3000; done
echo "sysdrive write queue: all passed"
