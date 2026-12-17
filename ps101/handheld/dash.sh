# Sourced from build.sh. Keep upstream files unmodified.
ui=${PINSTANT_DASHBOARD_DIR:-"$src/../../dashboard"}/src/ui
mkdir -p "$work/ui"
sed -e 's/^#if __has_include(<pgl\/pgl_fx.h>)/#if 0/' -e 's/pgl_init(w, h);/pgl_init(w\/3, h\/3);/' \
    -e 's/glViewport(0, 0, W, H);/glViewport(0, 0, W\/3, H\/3);/g' \
    -e 's/glViewport(x, H - (y + h), w, h);/glViewport(x\/3, (H-y-h)\/3, (w+2)\/3, (h+2)\/3);/' \
    "$ui/ui_gfx.c" >"$work/ui/ui_gfx.c"
sed -e '/#include "kernel.h"/d; /#include "kbd.h"/d' \
    -e 's/uint64_t now = read_cntpct(), f = read_cntfrq();/uint64_t now = 1, f = 1;/' \
    -e '/    uint64_t now = read_cntpct();/,/    kbd_poll(\&k);/d' \
    -e 's/remote_shell_info(o);/memset(o,0,sizeof *o);/;s/return remote_devmode_forced();/return 0;/;s/return remote_.*;/return -1;/' \
    "$src/kernel/shell_host.c" >"$work/ui/shell_host.c"
flags+=(-I"$work/pgl" -I"$ui" -I"$src/ui" -DPINSTANT_KERNEL_FALLBACK=1 -DUSE_UI2=1 -DUI_STUB_DATA=0)
for f in "$ui"/{ui,ui_qr,ui_atlas,ui_logos,pin_hints}.c "$work"/ui/{ui_gfx,shell_host}.c "$src/lib/json.c"; do
    o=$work/obj/dash-$(basename "$f").o
    if [[ ! -f $o || $f -nt $o || handheld/dash.sh -nt $o ]]; then
        "$gcc" "${flags[@]}" -O2 -c "$f" -o "$o"
    fi
    objects+=("$o")
done

sed -e 's/#include "pocket.h"/#include <stddef.h>\nstatic unsigned REPORT[64];\nextern void pgl_soft_present(const unsigned *,int,int);/' \
    -e 's/#define RASTER_H 480/#define RASTER_H 360/' \
    -e '/    unsigned \*dst=(unsigned\*)fb;/,/flip();REPORT/c\    pgl_soft_present(canvas[0],RASTER_W,RASTER_H);' \
    -e '/^void invite(void)/,/^}/d' "$src/../r40/pocket/raster.c" > "$work/ui/pocket.c"
