"""Host test of the performance overlay, OS settings and their previews.

  python3 test/perf_overlay_host/run.py                 run every check
  python3 test/perf_overlay_host/run.py --previews DIR  also write PNG previews (1920x1080)
  python3 test/perf_overlay_host/run.py --bench         also time one paint per level on this host

Production perf_overlay.c, os_settings.c, os_settings_store.c and the
mini-dash drawing kit are compiled unchanged; see test_perf_overlay.c.
"""
from pathlib import Path
import os, re, shlex, struct, subprocess, sys, tempfile, zlib

root = Path(__file__).resolve().parents[2]
here = Path(__file__).resolve().parent
sources = ['test/perf_overlay_host/test_perf_overlay.c', 'src/kernel/os_settings.c', 'src/kernel/os_settings_store.c',
           'src/kernel/sysui_draw.c', 'src/kernel/sysui_font.c', 'src/lib/json.c', 'src/net/devmode.c']
cc = os.environ.get('CC', 'cc')
warn = ['-std=gnu11', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-DHOST', '-DGUEST_HOST',
        '-I' + str(root / 'src/kernel'), '-I' + str(root / 'src/net')]

def build(out, extra):
    subprocess.run([cc, *warn, *extra, *[str(root / s) for s in sources], '-lm', '-o', str(out)], check=True)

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

def structure():
    """Developer mode and the overlay are separate: one call, one direction."""
    remote = (root / 'src/net/remote.c').read_text(encoding='utf-8')
    used = set(re.findall(r'\b(os_settings_\w+|perf_overlay_\w+)\s*\(', remote))
    # One write (the developer-mode hint) and one read-only figure for GET /v1/perf.
    assert used == {'os_settings_devmode_hint', 'perf_overlay_cost'}, f'remote.c may only publish developer mode to the overlay: {used}'
    assert 'dev_fps' not in remote, 'the developer-only badge switch is gone'
    hint = re.search(r'void os_settings_devmode_hint\(int devmode\)\s*\{(.*?)\n\}', (root / 'src/kernel/os_settings.c').read_text(encoding='utf-8'), re.S).group(1)
    assert 'cur_level' not in hint and 'cur_corner' not in hint and 'stored, 1' not in hint, 'the hint must not store a choice'
    for name in ['os_settings.c', 'os_settings_store.c', 'perf_overlay.c', 'perf_overlay_sys.c', 'sysui_settings.c']:
        text = (root / 'src/kernel' / name).read_text(encoding='utf-8')
        code = re.sub(r'//[^\n]*|/\*.*?\*/', '', text, flags=re.S)
        for word in ['remote_', 'remote.h', 'devmode_effective', 'devmode_choice', 'listen_', 'pair_', 'tcp_', 'net_']:
            assert word not in code, f'{name} must not reach into developer mode / remote access ({word})'
    # the display path: one prepare per build, one ring store per counted latch, nothing per frame beyond that
    hvs = (root / 'src/kernel/hvs.c').read_text(encoding='utf-8')
    assert hvs.count('perf_overlay_prepare()') == 1 and hvs.count('perf_overlay_frame_latched(') == 1
    assert not re.search(r'perf_overlay\w*\([^)]*\)[^;]*;[^\n]*hvs_refresh', hvs)
    overlay = (root / 'src/kernel/perf_overlay.c').read_text(encoding='utf-8')
    for banned in ['malloc', 'hvs_flip', 'hvs_refresh', 'hvs_present', 'v3d_submit', 'mbox_']:
        assert banned not in overlay, f'perf_overlay.c must not call {banned}'
    # every entry of the ABI and the screenshot order are untouched by this feature
    assert 'OV_FPS' in hvs and hvs.count('n = capture_overlay(p, n, max, OV_FPS);') == 1
    print('structure PASS: remote.c -> os_settings is one-way; overlay never allocates, flips, refreshes or submits')

args = sys.argv[1:]
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    exe = tmp / 'perf'
    build(exe, ['-O1', '-DUSE_SMP=2', *shlex.split(os.environ.get('SANITIZE', '-fsanitize=address,undefined'))])
    subprocess.run([str(exe)], check=True)
    subprocess.run([str(exe), 'store'], check=True)
    subprocess.run([str(exe), 'early'], check=True)
    loads = [  # file text, level, corner, stored
        ('{\n  "version": 1,\n  "performance_overlay": { "level": "full", "corner": "bottom-left" }\n}\n', 4, 2, 1),
        ('{"performance_overlay":{"level":"graph","corner":"top-left"}}', 2, 0, 1),
        ('{"performance_overlay":{"level":"off","corner":"bottom-right"}}', 0, 3, 1),
        ('{"version":1}', 0, 1, 1),                                     # valid, no members: explicit defaults
        ('{"performance_overlay":{"level":"warp","corner":7}}', 0, 1, 1),  # unknown values: defaults for them
        ('{"performance_overlay":{"level":"fu', 0, 1, 0),               # truncated by a power cut
        ('\x00\x00\x00\x00', 0, 1, 0), ('not json', 0, 1, 0), ('[]', 0, 1, 0),
    ]
    for text, level, corner, stored in loads:
        (tmp / 'os-settings.json').write_bytes(text.encode('latin-1'))
        subprocess.run([str(exe), 'load', str(tmp / 'os-settings.json'), str(level), str(corner), str(stored)], check=True)
    print(f'settings file PASS: save, reload, defaults and {sum(1 for l in loads if not l[3])} corrupt files')
    # single-core kernels (USE_SMP < 2) have no chore core: the display path steps the sampler
    single = tmp / 'single'
    build(single, ['-O1', '-DUSE_SMP=0', '-DSINGLE_CORE_CHECK', *shlex.split(os.environ.get('SANITIZE', '-fsanitize=address,undefined'))])
    subprocess.run([str(single), 'single'], check=True)
    structure()
    if '--bench' in args:
        fast = tmp / 'bench'
        build(fast, ['-O2', '-DUSE_SMP=2'])
        subprocess.run([str(fast), 'bench'], check=True)
    if '--previews' in args:
        out = Path(args[args.index('--previews') + 1])
        out.mkdir(parents=True, exist_ok=True)
        subprocess.run([str(exe), 'preview', str(tmp)], check=True)
        for ppm in sorted(tmp.glob('*.ppm')):
            png(ppm, out / (ppm.stem + '.png'))
            print('wrote', out / (ppm.stem + '.png'))
