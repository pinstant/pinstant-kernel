#!/bin/bash
# capture_dash.sh <dashboard dir> <sdk dir> <out dir>: builds the dashboard's
# own host preview (its test/ui_host/build.sh recipe, with dash_theme_main.c in
# front for the theme) and captures its hint bar for the keyboard and each pad
# family in both themes: <out>/dash_<dark|light>_hint_<keys|xbox|playstation|nintendo>.ppm
# The dashboard tree is only read.
set -e
H="$(cd "$(dirname "$0")" && pwd)"; R="$1"; SDK="$2"; OUT="$3"; O="${TMPDIR:-/tmp}/padglyph-dash"; mkdir -p "$O/obj" "$OUT"
CF="-O2 -w -D_USE_MATH_DEFINES -I$R/test/support/pgl/include -I$SDK/include -DUI_STUB_DATA=1"
OBJS=""
for f in $R/test/support/pgl/pgl.c $R/test/support/pgl/pgl_fx.c $R/test/support/pgl/pgl_soft.c $R/src/ui/ui.c $R/src/ui/ui_gfx.c $R/src/ui/ui_logos.c $R/src/ui/ui_qr.c $R/src/ui/pin_hints.c $R/src/ui/ui_mock_shell.c; do
  o=$O/obj/$(basename $f .c).o; [ $o -nt $f ] || cc $CF -c $f -o $o; OBJS="$OBJS $o"; done
cc $CF -Dmain=ui_host_main -c $R/test/ui_host/ui_host.c -o $O/obj/ui_host.o
o=$O/obj/ui_atlas.o; [ $o -nt $R/src/ui/ui_atlas.c ] || cc -O1 -c $R/src/ui/ui_atlas.c -o $o
cc $OBJS $O/obj/ui_host.o $o "$H/dash_theme_main.c" -o $O/ui_host -lm
for t in dark light; do
  mkdir -p "$O/$t"
  PAD_GLYPHS_THEME=$t "$O/ui_host" "$O/$t" "$H/dash_hints.tour" > "$O/$t.log"
  for s in keys xbox playstation nintendo nintendo_xbox; do cp "$O/$t/hint_$s.ppm" "$OUT/dash_${t}_hint_$s.ppm"; done
done
echo "dashboard hint bars in $OUT"
