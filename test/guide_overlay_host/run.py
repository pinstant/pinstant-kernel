"""Host test of the guide overlay (docs/guide-overlay.md).

  python3 test/guide_overlay_host/run.py             run every check
  python3 test/guide_overlay_host/run.py --preview F  also write the panel over a picture (PPM, PNG if F ends .png)

Production guide_text.c, guide_ov.c and the mini-dash drawing kit, with a
fake HVS (test_guide.c). SPDX-License-Identifier: MIT
"""
from pathlib import Path
import os, re, struct, subprocess, sys, tempfile, zlib

root = Path(__file__).resolve().parents[2]
here = Path(__file__).resolve().parent
sources = ['test/guide_overlay_host/test_guide.c', 'src/kernel/guide_text.c', 'src/kernel/guide_ov.c',
           'src/kernel/sysui_draw.c', 'src/kernel/sysui_font.c']
cc = os.environ.get('CC', 'cc' if os.name != 'nt' else 'clang')
flags = ['-std=gnu11', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-DHOST', '-DGUEST_HOST',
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
    exe = Path(d) / ('guide_host' + ('.exe' if os.name == 'nt' else ''))
    subprocess.run([cc, *flags, *[str(root / s) for s in sources], '-o', str(exe)], check=True)
    args = [str(exe)]
    preview = sys.argv[sys.argv.index('--preview') + 1] if '--preview' in sys.argv else None
    ppm = Path(d) / 'guide.ppm'
    if preview: args.append(str(ppm))
    rc = subprocess.run(args).returncode
    if preview and ppm.exists():
        out = Path(preview)
        if out.suffix.lower() == '.png': png(ppm, out)
        else: out.write_bytes(ppm.read_bytes())
sys.exit(rc)
