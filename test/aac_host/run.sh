#!/bin/sh
# Host tests for the AAC decoder ABI (src/kernel/aacdec.c + src/faad2), with
# ASan and UBSan. From the repo root:
#   sh test/aac_host/run.sh            fixtures, API checks, 20000 fuzz configs
#   FUZZ=200000 SEED=7 sh test/aac_host/run.sh
# Fixtures (fx_*.inc, ADTS bytes; 0.5 s sines, ffmpeg's native AAC-LC encoder):
#   mono44: sine=1000:44100 volume=0.5, mono, 64k
#   st48:   440 Hz left + 1000 Hz right at 48 kHz, amerge, volume=0.5, 128k
#   s51:    440 Hz on all six channels (pan=5.1), volume=0.3, 192k (downmixed to stereo)
# faad2 against ffmpeg's decoder on longer LC streams: 81.6 / 101.5 dB SNR. faad2 emits
# nothing for the first packet; after that, packet k's samples are ffmpeg's packet k's.
set -e
out=${TMPDIR:-/tmp}/aac_host.$$
mkdir -p "$out"
F=src/faad2
# The same faad2 flags as build.sh (FAADF there).
FAADF="-DHAVE_STDINT_H=1 -DHAVE_STRING_H=1 -DHAVE_MEMCPY=1 -DHAVE_LRINTF=1 -DLC_ONLY_DECODER -DPACKAGE_VERSION=\"2.11.4\" -DAPPLY_DRC -I$F/include -I$F/libfaad"
SAN="-g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
for c in $F/libfaad/*.c; do
    cc $SAN $FAADF -w -c "$c" -o "$out/$(basename "$c" .c).o"
done
cc $SAN -Wall -Wextra -Werror -DUSE_AAC=1 -DAAC_HOST -Isrc/kernel -I$F/include -c src/kernel/aacdec.c -o "$out/aacdec.o"
cc $SAN -Wall -Wextra -Wno-sign-compare -Isrc/kernel -Itest/aac_host -c test/aac_host/aac_test.c -o "$out/aac_test.o"
cc $SAN -o "$out/aac_test" "$out"/*.o -lm
echo "== check"; "$out/aac_test" check
echo "== fuzz"; "$out/aac_test" fuzz "${FUZZ:-20000}" "${SEED:-1}"
rm -rf "$out"
