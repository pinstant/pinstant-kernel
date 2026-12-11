"""The live view's fixed memory range (liveview.c) against every other fixed
claim in the sources and the memory map table in PLATFORM_PLAN.md. Agent D."""
from pathlib import Path
import re
root = Path(__file__).resolve().parents[2]
src = root / 'src/kernel'
def num(text, pattern): return int(re.search(pattern, text)[1].rstrip('uUlL'), 0)
lv = (src / 'liveview.c').read_text()
lo = num(lv, r'#define LIVEVIEW_MEM_ADDR (0x[0-9A-Fa-f]+)')
size = num(lv, r'#define LIVEVIEW_MEM_BYTES (0x[0-9A-Fa-f]+)')
hi = lo + size
assert lo % (2 << 20) == 0 and size % (2 << 20) == 0, 'whole 2 MB blocks: one caching attribute per block (mmu.c)'
mmu = (src / 'mmu.c').read_text()
ram_end = num(mmu, r'return (0x[0-9A-Fa-f]+)UL;\s+// typical 4 GB')
assert hi <= ram_end < 0x40000000, 'below 1 GB (the HVS bus alias) and inside ARM RAM (cached)'
pool = (src / 'v3d_pool.h').read_text()
claims = {
    'kernel image': (0x80000, num((root / 'link.ld').read_text(), r'ASSERT\(_end <= (0x[0-9A-Fa-f]+)')),
    'write queue': (num((src / 'sysdrive.c').read_text(), r'#define WQ_DATA_ADDR (0x[0-9A-Fa-f]+)'), 0x12800000),
    'sector cache': (num((src / 'sysdrive.c').read_text(), r'#define RC_DATA_ADDR (0x[0-9A-Fa-f]+)'), 0x12C00000),
    'pak': (num((src / 'quake_glue.c').read_text(), r'#define QUAKE_PAK_ADDR (0x[0-9A-Fa-f]+)'), None),
    'persistent log': (num((src / 'klog.c').read_text(), r'#define KLOG_PERSIST_ADDR (0x[0-9A-Fa-f]+)'), None),
    'second GPU arena': (num(pool, r'#define V3D_POOL2_BASE\s+(0x[0-9A-Fa-f]+)'), None),
    'firmware device tree': (0x2E000000, 0x30000000),
    'mini-dash panel': (num((src / 'sysui.c').read_text(), r'#define SYSUI_PANEL_MEM_ADDR (0x[0-9A-Fa-f]+)'), None),
}
claims['mini-dash panel'] = (claims['mini-dash panel'][0], claims['mini-dash panel'][0] + num((src / 'sysui.c').read_text(), r'#define SYSUI_PANEL_MEM_BYTES (0x[0-9A-Fa-f]+)'))
claims['pak'] = (claims['pak'][0], claims['pak'][0] + (64 << 20))
claims['persistent log'] = (claims['persistent log'][0], claims['persistent log'][0] + (2 << 20))
claims['second GPU arena'] = (claims['second GPU arena'][0], claims['second GPU arena'][0] + (num(pool, r'#define V3D_POOL2_MB\s+(\d+)') << 20))
loader = (src / 'loader.c').read_text()
slots = re.findall(r'\{ (0x[0-9A-F]+)ULL, (0x[0-9A-F]+)ULL \}', loader[loader.index('slot_mem[SLOT_COUNT]'):])
assert len(slots) == 6
for n, (b, s) in enumerate(slots): claims['slot %d' % n] = (int(b, 0), int(b, 0) + int(s, 0))
for name, (a, b) in claims.items():
    assert b <= lo or a >= hi, 'the live view range overlaps ' + name
# not non-cacheable: the CPU composes into it and cleans it to DRAM for the HVS, like .fbmem
assert 'LIVEVIEW' not in mmu
# the table says the same
plan = (root / 'PLATFORM_PLAN.md').read_text()
row = '`0x%04X_%04X`..`0x%04X_%04X`' % (lo >> 16, lo & 0xFFFF, (hi - 1) >> 16, (hi - 1) & 0xFFFF)
assert row in plan and 'liveview.c' in plan[plan.index(row):plan.index(row) + 600], 'PLATFORM_PLAN.md 1a must claim ' + row
# and the frame and the still fit (also a _Static_assert in liveview.c)
assert 1920 * 1080 * 4 <= 0x800000 and 0x800000 + 960 * 540 * 4 <= size
print('live view memory claim PASS: 0x%08X..0x%08X, clear of %d other claims, cached, in the memory map' % (lo, hi - 1, len(claims)))
