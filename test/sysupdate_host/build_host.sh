#!/usr/bin/env bash
set -euo pipefail
CC=${CC:-gcc}
TLS=(-Isrc/mbedtls/include -Isrc/mbedtls/kernel '-DMBEDTLS_CONFIG_FILE="mbedtls_config_kernel.h"')
CF=(-O1 -g -Wall -Wno-unused-function -Wno-format-truncation -DSTORAGE_HOST -DSYSUPDATE_HOST -DCLOCK_HOST -DKTLS_HOST -fsanitize=address,undefined)
mkdir -p objects
jobs=()
for source in src/mbedtls/library/*.c; do
    "$CC" -O2 -w "${TLS[@]}" -c "$source" -o "objects/$(basename "$source" .c).o" &
    jobs+=("$!")
    if [ "${#jobs[@]}" -ge "${BUILD_JOBS:-8}" ]; then
        for job in "${jobs[@]}"; do wait "$job"; done
        jobs=()
    fi
done
for job in "${jobs[@]}"; do wait "$job"; done
"$CC" "${CF[@]}" "${TLS[@]}" -o t test/sysupdate_host/test_sysupdate.c test/sysupdate_host/host_transport.c \
    src/kernel/{sysupdate,storage,blkq,sdpart,games}.c \
    src/lib/{json,sha256,tar,zstddeclib,stb_image_impl,http,clock}.c src/net/ktls.c \
    src/fatfs/{ff,ffunicode}.c objects/*.o
