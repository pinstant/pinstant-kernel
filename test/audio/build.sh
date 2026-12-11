#!/usr/bin/env bash
# Host test of the kernel mixer + IEC958 encoder: test/audio/build.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
ZIG="${ZIG:-$HOME/tools/zig/zig}"
OUT="${OUT:-build/test_audio}"
mkdir -p "$OUT"
if [ -x "$ZIG" ]; then CC=("$ZIG" cc); elif command -v cc >/dev/null; then CC=(cc); else CC=(clang); fi
LIBM="-lm"                                                  # sin() in the test: Linux needs libm
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) LIBM="";; esac  # Windows clang: it is in the CRT
# encoded streams' decoders (audio.c links them): built once
mkdir -p "$OUT/enc"
FAADF=(-DHAVE_STDINT_H=1 -DHAVE_STRING_H=1 -DHAVE_MEMCPY=1 -DHAVE_LRINTF=1 -DLC_ONLY_DECODER '-DPACKAGE_VERSION="2.11.4"' -DAPPLY_DRC -Isrc/faad2/include -Isrc/faad2/libfaad)
CODECALLOC=(-include src/codec/codec_alloc_override.h)
ENC=""
for f in src/codec/codecs.c src/codec/codec_vorbis.c src/codec/codec_aac_state.c src/faad2/libfaad/*.c; do
    [ "${f##*/}" != ps_dec.c ] || f=src/codec/codec_aac_ps.c
    o="$OUT/enc/$(basename "$f" .c).o"
    { [ "$o" -nt "$f" ] && [ "$o" -nt test/audio/build.sh ] && [ "$o" -nt src/codec/codec_alloc_override.h ] && [ "$o" -nt src/codec/codec_aac_state.h ] && [ "$o" -nt src/kernel/codec_state.h ] && [ "$o" -nt src/faad2/libfaad/ps_dec.c ]; } || "${CC[@]}" -O2 -g -w "${FAADF[@]}" "${CODECALLOC[@]}" -c "$f" -o "$o"
    ENC="$ENC $o"
done
"${CC[@]}" -DHOST -DUSE_AAC=1 -O1 -g -Wall -Isrc/faad2/include -c src/kernel/audenc.c -o "$OUT/enc/audenc.o"
ENC="$ENC $OUT/enc/audenc.o"
"${CC[@]}" -DHOST -O1 -g -Wall -c src/kernel/soundfile.c -o "$OUT/enc/soundfile.o"
ENC="$ENC $OUT/enc/soundfile.o"
"${CC[@]}" -DHOST -O2 -Wall -c src/kernel/audio_echo.c -o "$OUT/enc/audio_echo.o"
ENC="$ENC $OUT/enc/audio_echo.o"
"${CC[@]}" -DHOST -O2 -Wall -c src/kernel/codec_state.c -o "$OUT/enc/codec_state.o"
ENC="$ENC $OUT/enc/codec_state.o"
"${CC[@]}" -O2 -Wall -Wextra -Werror test/audio/codec_state_test.c src/kernel/codec_state.c -o "$OUT/codec_state_test"
"$OUT/codec_state_test"
mkdir -p "$OUT/enc/opus"
OPUSF=(-DOPUS_BUILD -DFIXED_POINT -DDISABLE_FLOAT_API -DVAR_ARRAYS -Isrc/opus/include -Isrc/opus/celt -Isrc/opus/silk -Isrc/opus/silk/fixed)
while IFS= read -r f; do
    f="${f%$'\r'}"; o="$OUT/enc/opus/${f//\//_}.o"
    [ "$o" -nt "src/opus/$f" ] || "${CC[@]}" -O2 -ffunction-sections -fdata-sections "${OPUSF[@]}" -w -c "src/opus/$f" -o "$o"
    ENC="$ENC $o"
done < src/opus/sources.txt
"${CC[@]}" -DHOST -O2 -Wall -c src/kernel/opus_stream.c -o "$OUT/enc/opus_stream.o"
ENC="$ENC $OUT/enc/opus_stream.o"
"${CC[@]}" -DHOST -O1 -g -Wall -Isrc/kernel test/audio/audio_test.c \
    src/kernel/audio.c src/kernel/hdmi_audio.c src/kernel/sine.c src/kernel/uisnd.c $ENC -o "$OUT/audio_test" $LIBM
"$OUT/audio_test"

# Static boot cue through actual sample/injection paths, including nested SMP locks.
for bootflags in "" "-DAUDIO_HOST_SMP -DSPIN_CHECK"; do
    "${CC[@]}" -DHOST $bootflags -O1 -g -Wall -Isrc/kernel test/audio/boot_audio_test.c \
        src/kernel/boot_audio.c src/kernel/boot_audio_data.c src/kernel/audio.c src/kernel/spin.c \
        src/kernel/hdmi_audio.c src/kernel/sine.c src/kernel/uisnd.c $ENC -o "$OUT/boot_audio_test" $LIBM
    "$OUT/boot_audio_test"
done
# programs' sounds / voices / streams (docs/audio-streams.md)
"${CC[@]}" -DHOST -O1 -g -Wall -Isrc/kernel test/audio/streams_test.c     src/kernel/audio.c src/kernel/hdmi_audio.c src/kernel/sine.c src/kernel/uisnd.c $ENC -o "$OUT/streams_test" $LIBM
"$OUT/streams_test"
# the owner filter: muffled / shut programs (docs/audio-filter.md). FILTER_PREVIEWS=dir also writes WAVs to listen to.
"${CC[@]}" -DHOST -O2 -g -Wall -Isrc/kernel test/audio/filter_test.c     src/kernel/audio.c src/kernel/hdmi_audio.c src/kernel/sine.c src/kernel/uisnd.c $ENC -o "$OUT/filter_test" $LIBM
"$OUT/filter_test" ${FILTER_PREVIEWS:+"$FILTER_PREVIEWS"}
# encoded streams (stage 5): decoders, gapless tracks, markers
"${CC[@]}" -DHOST -DUSE_AAC=1 -O1 -g -Wall -Isrc/kernel test/audio/enc_test.c \
    src/kernel/audio.c src/kernel/hdmi_audio.c src/kernel/sine.c src/kernel/uisnd.c $ENC -o "$OUT/enc_test" $LIBM
"$OUT/enc_test"
# the same with the real spinlock, mixer and game on two threads (USE_SMP=2's core 0 / core 1)
LIBT="-lpthread"
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) LIBT="";; esac
"${CC[@]}" -DHOST -DAUDIO_HOST_SMP -DSPIN_CHECK -O1 -g -Wall -Isrc/kernel test/audio/streams_smp_test.c     src/kernel/audio.c src/kernel/hdmi_audio.c src/kernel/sine.c src/kernel/uisnd.c src/kernel/spin.c $ENC -o "$OUT/streams_smp_test" $LIBM $LIBT
"$OUT/streams_smp_test"
# libpinshell's UI sound mixer (shell side of the same sound set), when the
# SDK checkout sits next to this project.
SDK="${PINSTANT_SDK:-../PinstantSDK}"
if [ -f "$SDK/runtime/libpinshell/shell_sound.c" ]; then
    diff --strip-trailing-cr -q src/kernel/uisnd.c "$SDK/runtime/libpinshell/uisnd.c" >/dev/null || { echo "uisnd.c: kernel and libpinshell copies differ"; exit 1; }
    "${CC[@]}" -O1 -g -Wall -I"$SDK/include" -I"$SDK/runtime/libpinshell" test/audio/shell_sound_test.c \
        "$SDK/runtime/libpinshell/shell_sound.c" "$SDK/runtime/libpinshell/uisnd.c" -o "$OUT/shell_sound_test"
    "$OUT/shell_sound_test"
fi
