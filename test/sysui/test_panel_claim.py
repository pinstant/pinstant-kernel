"""The mini-dash panel's fixed memory range (sysui.c) against every other
fixed claim in the sources and the memory map table in PLATFORM_PLAN.md, and
the rules that make memory outside the image safe for it: cleared before the
first use, cleaned to DRAM before the HVS reads it, cached, below 1 GB."""
from pathlib import Path
import re
root = Path(__file__).resolve().parents[2]
src = root / 'src/kernel'
def num(text, pattern): return int(re.search(pattern, text)[1].rstrip('uUlL'), 0)
ui = (src / 'sysui.c').read_text()
lo = num(ui, r'#define SYSUI_PANEL_MEM_ADDR (0x[0-9A-Fa-f]+)')
size = num(ui, r'#define SYSUI_PANEL_MEM_BYTES (0x[0-9A-Fa-f]+)')
hi = lo + size
assert lo % (2 << 20) == 0 and size % (4 << 20) == 0, 'whole 2 MB blocks (one caching attribute per block, mmu.c), two equal halves'
mmu = (src / 'mmu.c').read_text()
ram_end = num(mmu, r'return (0x[0-9A-Fa-f]+)UL;\s+// typical 4 GB')
assert hi <= ram_end < 0x40000000, 'below 1 GB (the HVS bus alias) and inside ARM RAM (cached)'
assert 'SYSUI_PANEL' not in mmu, 'cached like .fbmem: the CPU draws into it and cleans it to DRAM for the HVS'
pool = (src / 'v3d_pool.h').read_text()
lv = (src / 'liveview.c').read_text()
lv_lo = num(lv, r'#define LIVEVIEW_MEM_ADDR (0x[0-9A-Fa-f]+)')
claims = {
    'kernel image': (0x80000, num((root / 'link.ld').read_text(), r'ASSERT\(_end <= (0x[0-9A-Fa-f]+)')),
    'write queue': (num((src / 'sysdrive.c').read_text(), r'#define WQ_DATA_ADDR (0x[0-9A-Fa-f]+)'), 0x12800000),
    'sector cache': (num((src / 'sysdrive.c').read_text(), r'#define RC_DATA_ADDR (0x[0-9A-Fa-f]+)'), 0x12C00000),
    'live view (frame and still)': (lv_lo, lv_lo + num(lv, r'#define LIVEVIEW_MEM_BYTES (0x[0-9A-Fa-f]+)')),
    'persistent log': (num((src / 'klog.c').read_text(), r'#define KLOG_PERSIST_ADDR (0x[0-9A-Fa-f]+)'),) * 2,
    'second GPU arena': (num(pool, r'#define V3D_POOL2_BASE\s+(0x[0-9A-Fa-f]+)'),) * 2,
    'firmware device tree': (0x2E000000, 0x30000000),
}
claims['persistent log'] = (claims['persistent log'][0], claims['persistent log'][0] + (2 << 20))
claims['second GPU arena'] = (claims['second GPU arena'][0], claims['second GPU arena'][0] + (num(pool, r'#define V3D_POOL2_MB\s+(\d+)') << 20))
loader = (src / 'loader.c').read_text()
slots = re.findall(r'\{ (0x[0-9A-F]+)ULL, (0x[0-9A-F]+)ULL \}', loader[loader.index('slot_mem[SLOT_BG0]'):loader.index('bg_mem[')])
assert len(slots) == 4
for n, (b, s) in enumerate(slots): claims['slot %d' % n] = (int(b, 0), int(b, 0) + int(s, 0))
bgh = (src / 'bgsched.h').read_text()   # background programs: the pool, up to its cap
claims['background pool (low)'] = (num(bgh, r'#define BGPOOL_LO_BASE\s+(0x[0-9A-Fa-f]+)'), num(bgh, r'#define BGPOOL_LO_END\s+(0x[0-9A-Fa-f]+)'))
claims['background pool (high)'] = (num(bgh, r'#define BGPOOL_HI_BASE\s+(0x[0-9A-Fa-f]+)'), num(bgh, r'#define BGPOOL_HI_CAP\s+(0x[0-9A-Fa-f]+)'))
for name, (a, b) in claims.items():
    assert b <= lo or a >= hi, 'the mini-dash panel range overlaps ' + name
# both buffers fit (also a _Static_assert in sysui.c)
pw = num((src / 'sysui_int.h').read_text(), r'#define SU_PW\s+(\d+)')
hmax = num(ui, r'#define SU_HMAX (\d+)')
assert pw * hmax * 4 <= size // 2
# nothing of the panel is left in the image: no static array on the console side
console = ui[ui.index('#else', ui.index('#define PANEL_BYTES')):ui.index('#endif', ui.index('#define PANEL_BYTES'))]
assert 'panel_mem' not in console and 'static uint32_t' not in console
# memory that boot does not clear: cleared before the first use, and again at close
assert 'static void panel_ready(void) { if (!panel_cleared) panel_clear(); }' in ui
body = ui[ui.index('const uint32_t *sysui_panel('):ui.index('// ---- kernel glue')]
assert body.index('panel_ready();') < body.index('panel_at(panel_front ^ 1)') < body.index('return panel_shown ? panel_shown : panel;')
assert 'void sysui_close(void) { su_text_abort(); panel_clear();' in ui
# the HVS reads DRAM, not the cache
glue = ui[ui.index('// ---- kernel glue'):]
assert re.search(r'sysui_panel\([^;]*;\s*(?:[^\n]*\n){0,3}?\s*dcache_clean_range\(px', glue), 'the shown buffer is cleaned before the HVS scans it'
# the table says the same
plan = (root / 'PLATFORM_PLAN.md').read_text()
row = '`0x%04X_%04X`..`0x%04X_%04X`' % (lo >> 16, lo & 0xFFFF, (hi - 1) >> 16, (hi - 1) & 0xFFFF)
assert row in plan and 'sysui.c' in plan[plan.index(row):plan.index(row) + 600], 'PLATFORM_PLAN.md 1a must claim ' + row
print('mini-dash panel memory claim PASS: 0x%08X..0x%08X, clear of %d other claims, cached, cleared before use, in the memory map' % (lo, hi - 1, len(claims)))
