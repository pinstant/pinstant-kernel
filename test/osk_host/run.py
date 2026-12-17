"""Host test of the OS on-screen keyboard (docs/on-screen-keyboard.md).

  python3 test/osk_host/run.py              run every check
  python3 test/osk_host/run.py --shots DIR  also write the panel over a picture (PNG) for each look

Production osk_core.c, osk_ov.c, keylayout.c, pin_hints.c, inputhint.c and
the mini-dash's palette, with a fake HVS (test_osk.c). GPL-2.0-or-later.
"""
from pathlib import Path
import os, re, struct, subprocess, sys, tempfile, zlib

root = Path(__file__).resolve().parents[2]
sources = ['test/osk_host/test_osk.c', 'src/kernel/osk_core.c', 'src/kernel/osk_ov.c', 'src/kernel/keylayout.c',
           'src/kernel/pin_hints.c', 'src/kernel/inputhint.c', 'src/kernel/sysui_draw.c', 'src/kernel/sysui_font.c']
cc = os.environ.get('CC', 'cc' if os.name != 'nt' else 'clang')
flags = ['-std=gnu11', '-g', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-DHOST', '-DGUEST_HOST',
         '-D_CRT_SECURE_NO_WARNINGS', '-I' + str(root / 'src/kernel'), '-I' + str(root / 'src/net')]


def png(ppm, out):
    data = ppm.read_bytes()
    m = re.match(rb'P6\s+(\d+)\s+(\d+)\s+255\s', data)
    w, h = int(m.group(1)), int(m.group(2))
    rgb = data[m.end():]
    raw = b''.join(b'\x00' + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    def chunk(kind, body):
        return struct.pack('>I', len(body)) + kind + body + struct.pack('>I', zlib.crc32(kind + body) & 0xffffffff)
    out.write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                    chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))


with tempfile.TemporaryDirectory() as d:
    exe = Path(d) / ('osk_host' + ('.exe' if os.name == 'nt' else ''))
    subprocess.run([cc, *flags, *[str(root / s) for s in sources], '-o', str(exe)], check=True)
    shots = Path(sys.argv[sys.argv.index('--shots') + 1]) if '--shots' in sys.argv else None
    args = [str(exe)] + ([d] if shots else [])
    rc = subprocess.run(args).returncode
    if shots:
        shots.mkdir(parents=True, exist_ok=True)
        for p in sorted(Path(d).glob('*.ppm')):
            png(p, shots / (p.stem + '.png'))
            print('wrote', shots / (p.stem + '.png'))
sys.exit(rc)
