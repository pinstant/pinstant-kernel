case $kind in
 smoke) opts+=(-DSMOKE);;
 pocket) ;;
 bench) opts+=(-DBENCH);;
 standalone) base=0x40008000; opts+=(-DSTANDALONE);;
 *) exit 1;;
esac
opts+=(-DLIBC_HEAP_BASE=0x45000000UL -DLIBC_HEAP_SIZE=0xb000000UL)
src+=(cpu.S platform.c runtime.c div.S apps.c ../../src/libc/{stdlib,string,stdio,math}.c)
F=../../src/fatfs
sed -E 's/^#define FF_FS_READONLY.*/#define FF_FS_READONLY 1/;s/^#define FF_(USE_MKFS|USE_CHMOD|USE_EXPAND|FS_EXFAT|LBA64|USE_LABEL).*/#define FF_\1 0/;s/^#define FF_VOLUMES.*/#define FF_VOLUMES 1/' $F/ffconf.h > "$out/ffconf.h"
opts+=(-I$F -include "$out/ffconf.h")
src+=(storage.c $F/ff.c $F/ffunicode.c)
N=$root/nes
[[ -d $N/src ]] || N=$root/projects/nes-engine
python3 starline.py
mkdir -p "$out/$kind"
# Clang armv7 supports 128-bit vectors but lacks the unused scalar union member.
sed '/unsigned __int128 u128;/d' "$N/vendor/binjnes/vec.h" > "$out/$kind/arm_vec.h"
# Preserve APU timing and DMC fetches. Skip the audio output filter while muted.
sed '/Store twice so we don.t have to wrap/i\
  return;
' "$N/vendor/binjnes/emulator.c" > "$out/$kind/core.c"

opts+=(-I$out -I$N/src -I$N/vendor/binjnes -DBINJNES_CLANG -DBINJNES_VEC_EXTENSIONS=1 -Wno-format)
src+=(cart_player.c ../../src/lib/sha256.c library.c engine.c $N/src/nes.c $N/vendor/binjnes/{cartdb,common}.c "$out/$kind/core.c")
if [[ $kind != smoke ]];then
 src+=(modules.c)
 opts+=(-DPIN_PROFILE_R40)
 source frontend.sh
fi
source gb.sh
A=$root/sdk/ports/atari2600/src
opts+=(-I$A)
src+=(a26_player.c "$A/z26_core.c")
