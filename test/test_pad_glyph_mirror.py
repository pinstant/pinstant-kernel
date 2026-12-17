"""The mini-dash's button hints mirror the dashboard's (src/kernel/sysui_glyph.c).

sysui_glyph.c records the SHA-256 of the dashboard source it was written
against: the hint-bar section of dashboard/src/ui/ui.c (key_cap, pad_glyph,
pad_for_key, draw_hints) and style_kind in dashboard/src/main.c (which pad
families get their own glyphs). If the dashboard changes either, this fails
until sysui_glyph.c follows and the hash is renewed:

    python test/test_pad_glyph_mirror.py            check (skips without a dashboard checkout)
    python test/test_pad_glyph_mirror.py --update   after bringing sysui_glyph.c in line

The dashboard is found at $PINSTANT_DASHBOARD_DIR or ../dashboard (the superproject layout).
"""
from pathlib import Path
import hashlib, os, re, sys

root = Path(__file__).resolve().parents[1]
GLYPH = root / 'src/kernel/sysui_glyph.c'


def section(text, start, end):
    a = text.index(start)
    return text[a:text.index(end, a)]


def reference_hash(dashboard):
    ui = (Path(dashboard) / 'src/ui/ui.c').read_text(encoding='utf-8')
    main = (Path(dashboard) / 'src/main.c').read_text(encoding='utf-8')
    parts = [section(ui, '// ------------------------------------------------------------------ hint bar', 'static void draw_auto_games_status'),
             section(main, 'static int style_kind(', '\n}\n')]
    norm = '\n'.join(line.rstrip() for part in parts for line in part.replace('\r\n', '\n').split('\n'))
    return hashlib.sha256(norm.encode('utf-8')).hexdigest()


def recorded_hash():
    return re.search(r'#define SU_GLYPH_MIRROR_SHA256 "([^"]*)"', GLYPH.read_text(encoding='utf-8')).group(1)


def main():
    dash = os.environ.get('PINSTANT_DASHBOARD_DIR') or root.parent / 'dashboard'
    if not (Path(dash) / 'src/ui/ui.c').is_file():
        print('pad glyph mirror: no dashboard checkout (set PINSTANT_DASHBOARD_DIR), skipped')
        return 0
    want = reference_hash(dash)
    for f in ('pin_hints.c', 'pin_hints.h'):     # the shared control-hint code: verbatim copies (SDK docs/control-hints.md)
        mine, theirs = root / 'src/kernel' / f, Path(dash) / 'src/ui' / f
        if theirs.is_file() and mine.read_bytes().replace(b'\r\n', b'\n') != theirs.read_bytes().replace(b'\r\n', b'\n'):
            print('pad glyph mirror: FAIL - src/kernel/%s differs from the dashboard\'s src/ui/%s (copy the SDK\'s)' % (f, f))
            return 1
    if '--update' in sys.argv:
        raw = GLYPH.read_bytes().decode('utf-8')
        GLYPH.write_bytes(re.sub(r'(#define SU_GLYPH_MIRROR_SHA256 ")[^"]*(")', r'\g<1>%s\g<2>' % want, raw).encode('utf-8'))
        print('pad glyph mirror: recorded', want)
        return 0
    if recorded_hash() != want:
        print('pad glyph mirror: FAIL - the dashboard\'s hint bar or pad families changed.\n'
              '  dashboard  %s\n  recorded   %s\n'
              'Bring src/kernel/sysui_glyph.c (and sysui_sys.c style_kind) in line, then run with --update.' % (want, recorded_hash()))
        return 1
    print('pad glyph mirror: sysui_glyph.c matches the dashboard\'s hint bar (%s)' % want[:12])
    return 0


if __name__ == '__main__':
    sys.exit(main())
