# Shared dashboard and statically linked SDK game. Sourced from
# full.sh on ARM and uefi/build.sh on x86-64, in the Pocket directory.
 P=$root/dashboard/test/support/pgl
 U=$root/dashboard/src/ui
 B=$out/$kind
 mkdir -p "$B"
if [[ $kind == uefi ]]; then
 sed 's/^#if __has_include(<pgl\/pgl_fx.h>)/#if 0/' "$U/ui_gfx.c" > "$B/gfx.c"
else
sed -e 's/^#if __has_include(<pgl\/pgl_fx.h>)/#if 0/' -e 's/pgl_init(w, h);/pgl_init(640, 480);/' -e 's/glViewport(0, 0, W, H);/glViewport(0, 0, 640, 480);/g' -e 's/glViewport(x, H - (y + h), w, h);/glViewport(x*640\/W, (H-y-h)*480\/H, (x+w)*640\/W-x*640\/W, (H-y)*480\/H-(H-y-h)*480\/H);/' $U/ui_gfx.c > "$B/gfx.c"
fi
 python3 adapt.py "$kind"
 python3 offline.py >"$B/offline.c"
 S=$root/sdk/games/snake/src
 src+=(game.c "$B/snake.c" "$B/snake_pgl.c" "$B/events.c" "$S/gfx.c" ../../src/lib/stb_image_impl.c)
 mv "$B/gfx.c" "$B/dashboard_gfx.c"
 opts+=(-DPIN_ALLOW_DIRECT_INPUT -I$S -I$B -include compat.h -I$P -I$P/include -I$root/sdk/include -I$U)
 src+=(../../src/kernel/pin_hints.c $U/ui_bg_builtin.c "$B/ui.c" $U/ui{_atlas,_logos,_qr}.c "$B/dashboard_gfx.c" "$B/offline.c" $P/pgl{,_fx}.c shell.c raster.c label.c)
