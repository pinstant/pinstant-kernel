G=$root/sdk/ports/gameboy
src+=(gb_player.c "$G/src/sb_libc.c" "$G"/sameboy/Core/*.c)
gbflags=(-std=gnu11 -DPINSTANT -DGB_INTERNAL -DGB_DISABLE_DEBUGGER -DGB_DISABLE_CHEATS -DGB_DISABLE_REWIND -DGB_DISABLE_TIMEKEEPING '-DGB_VERSION="1.0.5"' '-DGB_COPYRIGHT_YEAR="2026"' -I$G/src -I$G/src/compat -I$G/sameboy/Core -include sb_compat.h -w)
