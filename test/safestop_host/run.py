"""Host test of the save-first stop rules (src/kernel/safestop.c)."""
from pathlib import Path
import os, subprocess, sys
root = Path(__file__).resolve().parents[2]
out = root / 'build'; out.mkdir(exist_ok=True)
exe = out / ('safestop_test.exe' if os.name == 'nt' else 'safestop_test')
subprocess.run([os.environ.get('CC', 'clang'), '-O1', '-g', '-Wall', '-Wextra', '-DHOST',
                str(root / 'test/safestop_host/test_safestop.c'), str(root / 'src/kernel/safestop.c'), '-o', str(exe)], check=True)
rc = subprocess.run([str(exe)]).returncode
cards = out / ('safestop_cards.exe' if os.name == 'nt' else 'safestop_cards')
src = ['test/safestop_host/test_cards.c', 'src/kernel/safestop_ui.c', 'src/kernel/sysui_glyph.c', 'src/kernel/pin_hints.c', 'src/kernel/sysui_draw.c',
       'src/kernel/sysui_font.c', 'src/kernel/watch.c', 'src/kernel/guest.c', 'src/lib/json.c', 'src/ui/ui_atlas.c']
subprocess.run([os.environ.get('CC', 'clang'), '-O1', '-g', '-Wall', '-Wextra', '-Wno-unused-parameter', '-DHOST', '-DGUEST_HOST', '-DWATCH_HOST',
                '-I' + str(root / 'src/kernel'), *[str(root / s) for s in src], '-lm', '-o', str(cards)], check=True)
rc |= subprocess.run([str(cards)], cwd=root).returncode
sys.exit(rc)
