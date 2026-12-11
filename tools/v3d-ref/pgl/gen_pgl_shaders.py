#!/usr/bin/env python3
# gen_pgl_shaders.py - writes src/kernel/pgl_shaders.h from the pgl reference
# dumps (see run_pgl_capture.sh):
#   pgl_mesa_dump.txt          "PGL ..." lines from mesa_pgl_dump.patch
#   pgl_v3dv_cl_dump.txt       V3D_DEBUG=cl  (decoded CLs, shader records, BOs)
#   pgl_v3dv_shaders_dump.txt  V3D_DEBUG=vs,fs,qpu (annotated QPU disassembly)
#   v3d_packet.xml             Mesa's packet/struct description (copied from
#                              src/broadcom/cle, MIT) to decode texture/sampler state
# Pure python 3, no dependencies; runs on Windows or in WSL:
#   python gen_pgl_shaders.py -o ../../../src/kernel/pgl_shaders.h
# Fails loudly (exit != 0) on anything it does not understand.
import argparse, os, re, struct, sys
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))

# The variants pgl uses, in pipeline/draw order of pgl_capture.c. TEX_BLEND
# (draw 3) uses the TEX shaders; it exists to show the blend packets.
VARIANTS = ['TEX', 'TEX_ATEST', 'COLOR']
DRAWS = ['TEX', 'TEX_ATEST', 'COLOR', 'TEX_BLEND']
VARIANT_SRC = {
    'TEX': ('pgl_tex.vert', 'pgl_tex.frag'),
    'TEX_ATEST': ('pgl_tex.vert', 'pgl_tex_atest.frag'),
    'COLOR': ('pgl_color.vert', 'pgl_color.frag'),
}
# Viewport/depth range pgl_capture.c used (for the uniform self-check).
CAP_W, CAP_H, CAP_ZMIN, CAP_ZMAX = 320, 240, 0.0, 1.0
VK_FORMAT_R8G8B8A8_UNORM = 37

# Mesa enum quniform_contents -> our enum. Anything else is fatal.
UNIF_MAP = [
    ('QUNIFORM_CONSTANT',          'PGL_U_CONSTANT',    'data is the value'),
    ('QUNIFORM_VIEWPORT_X_SCALE',  'PGL_U_VP_X_SCALE',  'float: viewport.width/2 * 256'),
    ('QUNIFORM_VIEWPORT_Y_SCALE',  'PGL_U_VP_Y_SCALE',  'float: viewport.height/2 * 256'),
    ('QUNIFORM_VIEWPORT_Z_SCALE',  'PGL_U_VP_Z_SCALE',  'float: maxDepth - minDepth'),
    ('QUNIFORM_VIEWPORT_Z_OFFSET', 'PGL_U_VP_Z_OFFSET', 'float: minDepth'),
    ('QUNIFORM_TMU_CONFIG_P0',     'PGL_U_TMU_P0',      'texture state addr + (data & 0xffffff)'),
    ('QUNIFORM_TMU_CONFIG_P1',     'PGL_U_TMU_P1',      'sampler state addr + (data & 0xffffff)'),
]
UNIF_TO_PGL = {m: p for m, p, _ in UNIF_MAP}
STAGES = [('vs', 'MESA_SHADER_VERTEX'), ('cs', 'MESA_SHADER_VERTEX_BIN'), ('fs', 'MESA_SHADER_FRAGMENT')]


def die(msg):
    sys.exit('gen_pgl_shaders.py: ' + msg)


def f32(u):
    return struct.unpack('<f', struct.pack('<I', u & 0xffffffff))[0]


def u32(f):
    return struct.unpack('<I', struct.pack('<f', f))[0]


# --------------------------------------------------------------------------
# pgl_mesa_dump.txt

def parse_mesa_dump(path):
    d = {'rev': None, 'pipelines': {}, 'images': {}, 'slices': {}, 'texstate': {},
         'sampler': None, 'draws': {}}
    cur_pipe = None
    cur_shader = None
    cur_draw = None
    cur_stream = None
    for ln in open(path, encoding='utf-8'):
        t = ln.split()
        if not t or t[0] != 'PGL':
            continue
        k = t[1]
        if k == 'MESA_REV':
            d['rev'] = t[2]
        elif k == 'PIPELINE_BEGIN':
            cur_pipe = t[3]
            d['pipelines'][cur_pipe] = {}
        elif k == 'PIPELINE_END':
            cur_pipe = None
        elif k == 'SHADER_BEGIN':
            kv = dict(x.split('=') for x in t[2:])
            cur_shader = {'stage': kv['stage'], 'prog': int(kv['prog']), 'qpu': [], 'unif': [],
                          'prog_data': {}, 'vs': {}, 'fs': {}}
        elif k == 'QPU_COUNT':
            cur_shader['qpu_count'] = int(t[2])
        elif k == 'QPU':
            assert int(t[2]) == len(cur_shader['qpu'])
            cur_shader['qpu'].append(int(t[3], 16))
        elif k == 'UNIF_COUNT':
            cur_shader['unif_count'] = int(t[2])
        elif k == 'UNIF':
            assert int(t[2]) == len(cur_shader['unif'])
            cur_shader['unif'].append((int(t[3]), t[4], int(t[5], 16)))
        elif k == 'PROG':
            cur_shader['prog_data'] = dict(x.split('=') for x in t[2:])
        elif k == 'VS':
            cur_shader['vs'] = dict(x.split('=') for x in t[2:])
        elif k == 'VS_VATTR_SIZES':
            cur_shader['vs']['vattr_sizes'] = [int(x) for x in t[2:]]
        elif k == 'VS_DRIVER_LOCATION_MAP':
            cur_shader['vs']['driver_location_map'] = [int(x) for x in t[2:]]
        elif k == 'FS':
            cur_shader['fs'] = dict(x.split('=') for x in t[2:])
        elif k == 'FS_INPUT_SLOTS':
            cur_shader['fs']['input_slots'] = t[2:]
        elif k == 'SHADER_END':
            s = cur_shader
            if len(s['qpu']) != s['qpu_count'] or len(s['unif']) != s['unif_count']:
                die('truncated shader block for %s prog %d' % (s['stage'], s['prog']))
            if cur_pipe is not None:
                d['pipelines'][cur_pipe][s['stage']] = s
            cur_shader = None
        elif k == 'IMAGE':
            kv = dict(x.split('=') for x in t[2:])
            d['images'][int(kv['fmt'])] = {a: int(b) for a, b in kv.items()}
        elif k == 'SLICE':
            kv = {a: int(b) for a, b in (x.split('=') for x in t[2:])}
            d['slices'].setdefault(kv['fmt'], []).append(kv)
        elif k == 'TEXSTATE':
            kv = dict(x.split('=') for x in t[3:] if '=' in x)
            d['texstate'][int(kv['fmt'])] = {'base_offset_in_bo': int(kv['base_offset_in_bo']),
                                             'bytes': bytes.fromhex(kv['bytes'])}
        elif k == 'SAMPLER':
            kv = dict(x.split('=') for x in t[3:] if '=' in x)
            if d['sampler'] is not None:
                die('more than one sampler in the capture')
            d['sampler'] = bytes.fromhex(kv['bytes'])
        elif k == 'DRAW_BEGIN':
            cur_draw = t[3]
            d['draws'][cur_draw] = {}
        elif k == 'DRAW_END':
            cur_draw = None
        elif k == 'UNIFSTREAM':
            kv = dict(x.split('=') for x in t[2:])
            cur_stream = []
            d['draws'][cur_draw][kv['stage']] = cur_stream
        elif k == 'UNIFVAL':
            kv = dict(x.split('=') for x in t[4:])
            cur_stream.append((t[3], int(kv['data'], 16), int(kv['value'], 16)))
    if d['rev'] is None:
        die('no "PGL MESA_REV" line in ' + path)
    return d


# --------------------------------------------------------------------------
# pgl_v3dv_shaders_dump.txt: annotated disassembly per (stage, prog)

def parse_disasm(path):
    out = {}
    cur = None
    hdr = re.compile(r'^(MESA_SHADER_\w+) prog (\d+)/\d+ QPU:$')
    for ln in open(path, encoding='utf-8'):
        ln = ln.rstrip('\n')
        m = hdr.match(ln)
        if m:
            cur = []
            out[(m.group(1), int(m.group(2)))] = cur
            continue
        if cur is not None:
            m = re.match(r'^0x([0-9a-f]{16}) (.*)$', ln)
            if m:
                text = re.sub(r'\s+;', ' ;', m.group(2).strip())
                text = re.sub(r'\s{2,}', ' ', text)
                cur.append((int(m.group(1), 16), text))
            else:
                cur = None
    return out


# --------------------------------------------------------------------------
# pgl_v3dv_cl_dump.txt (Mesa clif dump)

def clif_value(v):
    v = v.split('/*')[0].strip()
    if v.startswith('['):
        return ('addr', v)
    try:
        return int(v, 0)
    except ValueError:
        return float(v)


def parse_cl_dump(path):
    lines = [l.rstrip('\n') for l in open(path, encoding='utf-8')]
    res = {'bcl': [], 'rcl': [], 'gen': [], 'records': [], 'buffers': {}}
    i = 0
    cur_list = None
    cur_buf = None
    rec = None
    while i < len(lines):
        ln = lines[i]
        if ln.startswith('@buffer '):
            cur_buf = ln.split()[1] if len(ln.split()) == 2 else ln[len('@buffer '):]
            cur_list = None
        elif ln.startswith('@format ctrllist'):
            cur_list = []
            res.setdefault('lists', []).append(cur_list)
        elif ln.startswith('@format binary'):
            m = re.search(r'\[(.+)\+0x([0-9a-f]+)\]', ln)
            words = []
            j = i + 1
            while j < len(lines) and lines[j].startswith('0x'):
                words += [int(w, 16) for w in lines[j].split()]
                j += 1
            res['buffers'].setdefault(m.group(1), []).append((int(m.group(2), 16), words))
            cur_list = None
            i = j
            continue
        elif ln.startswith('@format shadrec_gl_main'):
            rec = {'main': {}, 'attrs': []}
            res['records'].append(rec)
            cur_list = rec['main']
        elif ln.startswith('@format shadrec_gl_attr'):
            a = {}
            rec['attrs'].append(a)
            cur_list = a
        elif ln.startswith('@') or ln.strip() == '':
            if isinstance(cur_list, dict):
                cur_list = None
        elif cur_list is not None:
            if isinstance(cur_list, dict):
                name, _, val = ln.strip().partition(': ')
                cur_list[name] = clif_value(val)
            elif ln.startswith('    '):
                name, _, val = ln.strip().partition(': ')
                cur_list[-1][1][name] = clif_value(val)
            else:
                cur_list.append((ln.strip(), {}))
        i += 1
    for l in res.get('lists', []):
        names = [p[0] for p in l]
        if 'TILE_BINNING_MODE_CFG' in names:
            res['bcl'] = l
        elif 'TILE_RENDERING_MODE_CFG_COMMON' in names:
            res['rcl'] = l
        elif 'BRANCH_IMPLICIT_TILE' in names:
            res['gen'] = l
    if not res['bcl'] or not res['rcl'] or not res['gen']:
        die('could not find BCL/RCL/generic tile list in the CL dump')
    return res


def split_draws(bcl):
    """Per-draw packet runs of the binner CL: everything after the previous
    draw (or after START_TILE_BINNING) up to and including VERTEX_ARRAY_PRIMS."""
    draws, cur, started = [], [], False
    for name, f in bcl:
        if name == 'START_TILE_BINNING':
            started = True
            continue
        if not started:
            continue
        cur.append((name, f))
        if name == 'VERTEX_ARRAY_PRIMS':
            draws.append(cur)
            cur = []
    return draws, cur


# --------------------------------------------------------------------------
# v3d_packet.xml struct decoder (V3D 4.2)

class Spec:
    def __init__(self, path, ver=42):
        self.root = ET.parse(path).getroot()
        self.ver = ver
        self.enums = {}
        for e in self.root.iter('enum'):
            if self._applies(e):
                self.enums[e.get('name')] = {int(v.get('value'), 0): v.get('name') for v in e.iter('value')}

    def _applies(self, e):
        return int(e.get('min_ver', 0)) <= self.ver <= int(e.get('max_ver', 999))

    def struct(self, name):
        for s in self.root.iter('struct'):
            if s.get('name') == name and self._applies(s):
                return s
        die('struct %s not in v3d_packet.xml for V3D %d' % (name, self.ver))

    def decode(self, name, data):
        s = self.struct(name)
        val = int.from_bytes(data, 'little')
        fields = []
        for f in s.iter('field'):
            st = f.get('start')
            start = int(st[:-1]) * 8 if st.endswith('b') else int(st)
            size = int(f.get('size'))
            fields.append((f.get('name'), start, size, f.get('type'), f))
        out = []
        for fname, start, size, ftype, f in fields:
            raw = (val >> start) & ((1 << size) - 1)
            if ftype == 'address':
                # low bits of an address word carry other fields
                for oname, ostart, osize, _, _ in fields:
                    if oname != fname and start <= ostart < start + size:
                        raw &= ~(((1 << osize) - 1) << (ostart - start))
            shown = raw
            note = ''
            m = re.match(r'([us])(\d+)\.(\d+)$', ftype or '')
            if m:
                if m.group(1) == 's' and raw & (1 << (size - 1)):
                    raw -= 1 << size
                shown = raw / float(1 << int(m.group(3)))
            elif ftype in self.enums:
                note = self.enums[ftype].get(raw, '?')
            else:
                vals = {int(v.get('value'), 0): v.get('name') for v in f.iter('value')}
                if raw in vals:
                    note = vals[raw]
            if f.get('minus_one') == 'true':
                shown = raw + 1
            out.append((fname, shown, note, ftype))
        return out


def safe_name(name):
    for a, b in {' ': '_', '/': '_', '[': '', ']': '', '(': '', ')': '', '-': '_', ':': '',
                 '.': '', ',': '', '=': '', '>': '', '#': '', '&': '', '*': '', '"': '',
                 '+': '', "'": ''}.items():
        name = name.replace(a, b)
    if not name[0].isalpha():
        name = '_' + name
    return name.lower()


# --------------------------------------------------------------------------
# checks

def check_disasm(variant, stage, shader, dis):
    key = (stage, shader['prog'])
    if key not in dis:
        die('no disassembly for %s prog %d' % key)
    d = dis[key]
    if [x[0] for x in d] != shader['qpu']:
        die('%s %s: QPU words from the patch differ from V3D_DEBUG=qpu disassembly' % (variant, stage))
    return [x[1] for x in d]


def expected_value(name, data, tex_addr, samp_addr):
    if name == 'QUNIFORM_CONSTANT':
        return data
    if name == 'QUNIFORM_VIEWPORT_X_SCALE':
        return u32(CAP_W * 0.5 * 256.0)
    if name == 'QUNIFORM_VIEWPORT_Y_SCALE':
        return u32(CAP_H * 0.5 * 256.0)
    if name == 'QUNIFORM_VIEWPORT_Z_SCALE':
        return u32(CAP_ZMAX - CAP_ZMIN)
    if name == 'QUNIFORM_VIEWPORT_Z_OFFSET':
        return u32(CAP_ZMIN)
    if name == 'QUNIFORM_TMU_CONFIG_P0':
        return tex_addr + (data & 0xffffff)
    if name == 'QUNIFORM_TMU_CONFIG_P1':
        return samp_addr + (data & 0xffffff)
    die('no formula for ' + name)


def find_words(cl, data):
    """Address of a byte string inside the dumped BO contents."""
    want = list(struct.unpack('<%dI' % (len(data) // 4), data))
    while len(want) > 1 and want[-1] == 0:      # the dump elides trailing zero words
        want.pop()
    hits = []
    for buf, chunks in cl['buffers'].items():
        m = re.search(r'_0x([0-9a-f]+)$', buf)
        base = int(m.group(1), 16)
        for off, words in chunks:
            for k in range(len(words) - len(want) + 1):
                if words[k:k + len(want)] == want:
                    hits.append(base + off + 4 * k)
    return hits


# --------------------------------------------------------------------------
# output helpers

def c_bool_or_int(v):
    if isinstance(v, float):
        return repr(v) + 'f'
    return str(v)


def record_initializer(fields, indent, skip_addr=True, fix=None):
    out = []
    for name, val in fields.items():
        if isinstance(val, tuple) and val[0] == 'addr':
            out.append('%s/* .%s: address, filled in by pgl */' % (indent, safe_name(name)))
            continue
        c = c_bool_or_int(val)
        if fix:
            c = fix(name, val, c)
        out.append('%s.%s = %s,' % (indent, safe_name(name), c))
    return out


def attr_fix(name, val, c):
    # Mesa's clif decoder prints a 2-bit "Vec size" of 0 as 4
    # (cle/v3d_decoder.c); the packed field must hold 0 for vec4.
    if name == 'Vec size' and val == 4:
        return '0 /* vec4: 4 is encoded as 0 in this 2-bit field */'
    if name == 'Maximum Index':
        return c + ' /* PER DRAW: vertex buffer size / stride (v3dv: c_vb->size / attr.stride) */'
    return c


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--dir', default=HERE, help='directory with the dumps (default: this script\'s)')
    ap.add_argument('--xml', default=None, help='v3d_packet.xml (default: <dir>/v3d_packet.xml)')
    ap.add_argument('-o', '--out', required=True)
    a = ap.parse_args()
    D = a.dir
    md = parse_mesa_dump(os.path.join(D, 'pgl_mesa_dump.txt'))
    dis = parse_disasm(os.path.join(D, 'pgl_v3dv_shaders_dump.txt'))
    cl = parse_cl_dump(os.path.join(D, 'pgl_v3dv_cl_dump.txt'))
    spec = Spec(a.xml or os.path.join(D, 'v3d_packet.xml'))

    # ---- variants
    for v in VARIANTS:
        p = md['pipelines'].get(v)
        if not p or any(s not in p for _, s in STAGES):
            die('pipeline %s: missing compiled stages in pgl_mesa_dump.txt' % v)
    used_types = set()
    for v in VARIANTS:
        for _, s in STAGES:
            for _, name, _ in md['pipelines'][v][s]['unif']:
                if name not in UNIF_TO_PGL:
                    die('%s %s uses uniform type %s which pgl does not map' % (v, s, name))
                used_types.add(name)

    # ---- texture + sampler state, and where v3dv put them
    ts = md['texstate'].get(VK_FORMAT_R8G8B8A8_UNORM)
    if ts is None or md['sampler'] is None:
        die('texture/sampler state of the RGBA8 texture missing')
    tex_hits = find_words(cl, ts['bytes'][:16])
    samp_hits = find_words(cl, md['sampler'][:24])
    if len(tex_hits) != 1:
        die('could not locate the texture state in the dumped BOs (%r)' % tex_hits)
    tex_addr = tex_hits[0]
    near = [h for h in samp_hits if tex_addr < h < tex_addr + 64]
    if len(near) != 1:
        die('could not locate the sampler state next to the texture state (%r)' % samp_hits)
    samp_addr = near[0]
    tex_dec = spec.decode('Texture Shader State', ts['bytes'])
    samp_dec = spec.decode('Sampler State', md['sampler'])
    slices = sorted(md['slices'][VK_FORMAT_R8G8B8A8_UNORM], key=lambda s: s['level'])
    image = md['images'][VK_FORMAT_R8G8B8A8_UNORM]
    tex_base = int.from_bytes(ts['bytes'][0:4], 'little') & ~0x3f

    # ---- per-draw uniform streams: order/type/data must equal the variant's
    # description list, and every value must match our formulas
    for i, dname in enumerate(DRAWS):
        vname = 'TEX' if dname == 'TEX_BLEND' else dname
        streams = md['draws'][dname]
        for _, s in STAGES:
            want = md['pipelines'][vname][s]['unif']
            got = streams[s]
            if [(n, dd) for _, n, dd in want] != [(n, dd) for n, dd, _ in got]:
                die('draw %s %s: uniform stream does not follow the description list' % (dname, s))
            for n, dd, val in got:
                e = expected_value(n, dd, tex_addr, samp_addr)
                if e != val:
                    die('draw %s %s: %s data 0x%x: v3dv wrote 0x%08x, formula gives 0x%08x' %
                        (dname, s, n, dd, val, e))

    # ---- shader records + per-draw packets from the CL dump
    draws, tail = split_draws(cl['bcl'])
    if len(draws) != len(DRAWS) or len(cl['records']) != len(DRAWS):
        die('expected %d draws/records in the CL dump, got %d/%d' % (len(DRAWS), len(draws), len(cl['records'])))
    for i, (pk, rec) in enumerate(zip(draws, cl['records'])):
        gl = [f for n, f in pk if n == 'GL_SHADER']
        if len(gl) != 1 or gl[0]['number of attribute arrays'] != len(rec['attrs']):
            die('draw %d: GL_SHADER attribute count does not match its record' % i)
    strip = lambda r: {k: v for k, v in r.items() if not (isinstance(v, tuple) and v[0] == 'addr')}
    if strip(cl['records'][3]['main']) != strip(cl['records'][0]['main']):
        die('TEX_BLEND shader record differs from TEX')
    # attribute record -> buffer offset (address relative to attribute 0's)
    def attr_offsets(rec):
        base = None
        offs = []
        for a_ in rec['attrs']:
            m = re.search(r'\+0x([0-9a-f]+)\]', a_['Address'][1])
            o = int(m.group(1), 16)
            base = o if base is None else base
            offs.append(o - base)
        return offs

    # cross-check record vs prog_data (what pack_shader_state_record uses)
    for i, v in enumerate(VARIANTS):
        r = cl['records'][i]['main']
        fs = md['pipelines'][v]['MESA_SHADER_FRAGMENT']
        if r['Number of varyings in Fragment Shader'] != int(fs['fs']['num_inputs']):
            die('%s: varyings count mismatch' % v)
        if r['Fragment shader does Z writes'] != int(fs['fs']['writes_z']):
            die('%s: writes_z mismatch' % v)

    # ------------------------------------------------------------------ emit
    o = []
    w = o.append
    rev = md['rev']
    w('// pgl_shaders.h - fixed QPU shader variants for pgl (the kernel\'s OpenGL 1.1')
    w('// subset for GLQuake) on V3D 4.2, plus everything needed to drive them from our')
    w('// own control lists. GENERATED by tools/v3d-ref/pgl/gen_pgl_shaders.py - do not')
    w('// edit; regenerate instead.')
    w('//')
    w('// Origin: the QPU code, uniform descriptions, shader-record and state values')
    w('// below are output of Mesa (https://gitlab.freedesktop.org/mesa/mesa, git %s):' % rev)
    w('// the V3D compiler (src/broadcom/compiler, Copyright (C) 2016-2019 Broadcom) and the')
    w('// v3dv Vulkan driver (src/broadcom/vulkan, Copyright (C) 2019 Raspberry Pi Ltd,')
    w('// based on the v3d driver Copyright (C) 2014-2017 Broadcom; Igalia authored much of')
    w('// v3dv), driven on Mesa\'s v3d drm-shim as a V3D 4.2 (V3D_GPU_ID=42). Mesa is MIT')
    w('// licensed: "Permission is hereby granted, free of charge, to any person obtaining a')
    w('// copy of this software ... The above copyright notice and this permission notice')
    w('// shall be included in all copies or substantial portions of the Software. THE')
    w('// SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND." Mesa source lines quoted')
    w('// in the notes below are (C) their respective authors under the same licence.')
    w('//')
    w('// Regenerate (dev PC only, nothing runs on the Pi):')
    w('//   1. tools/v3d-ref/build_mesa_ref.sh (WSL Ubuntu) builds Mesa + the v3d drm-shim.')
    w('//   2. SPIR-V: glslangValidator -V --vn pgl_tex_vert -o pgl_tex_vert.h pgl_tex.vert')
    w('//      (same for pgl_color.vert, pgl_tex.frag, pgl_tex_atest.frag, pgl_color.frag).')
    w('//   3. tools/v3d-ref/pgl/run_pgl_capture.sh (WSL): applies mesa_pgl_dump.patch to the')
    w('//      Mesa tree, runs pgl_capture.c and writes pgl_mesa_dump.txt,')
    w('//      pgl_v3dv_cl_dump.txt, pgl_v3dv_shaders_dump.txt.')
    w('//   4. python tools/v3d-ref/pgl/gen_pgl_shaders.py -o src/kernel/pgl_shaders.h')
    w('// The generator cross-checks itself: QPU words from the patch == V3D_DEBUG=qpu')
    w('// disassembly; every uniform v3dv wrote in the 4 captured draws == the formula')
    w('// documented below; record field values == compiler prog_data.')
    w('//')
    w('// Capture setup (pgl_capture.c): 320x240 B8G8R8A8_UNORM linear colour target (stored as')
    w('// RGBA8 + R/B swap like v3d.c), D24_UNORM_S8_UINT depth cleared to 1.0 and not stored,')
    w('// viewport (0,0,320,240) depth [0,1], depth test LEQUAL. Draws in one render pass:')
    w('// TEX, TEX_ATEST, COLOR (no blend, depth write on), TEX_BLEND (TEX shaders, blend')
    w('// SRC_ALPHA/ONE_MINUS_SRC_ALPHA, depth write off). Texture 64x64 R8G8B8A8_UNORM')
    w('// optimal tiling, 7 levels; sampler min/mag LINEAR, mipmap NEAREST, REPEAT, maxLod 1000.')
    w('// Vertex layout: one binding, stride 40: vec4 pos @0, vec2 uv @16, vec4 col @24.')
    w('//')
    w('// Shaders (Vulkan GLSL, tools/v3d-ref/pgl/*.vert|frag):')
    w('//   VS (TEX, TEX_ATEST): gl_Position = pos; v_uv = uv; v_col = col;')
    w('//   VS (COLOR):          gl_Position = pos; v_col = col;')
    w('//   FS TEX:       o = texture(tex, v_uv) * v_col;')
    w('//   FS TEX_ATEST: c = texture(tex, v_uv) * v_col; if (c.a <= 0.666) discard; o = c;')
    w('//   FS COLOR:     o = v_col;')
    w('//')
    notes(w, md, cl, tex_dec, samp_dec, slices, image, tex_addr, samp_addr, tex_base, ts, draws, tail)
    w('')
    w('#ifndef PGL_SHADERS_H')
    w('#define PGL_SHADERS_H')
    w('')
    w('#include <stdint.h>')
    w('#include "v3d42_pack.h"')
    w('')
    w('// Uniform stream entry types (the subset of Mesa\'s enum quniform_contents these')
    w('// shaders use). Each shader stage reads its uniforms strictly in array order; build')
    w('// one 32-bit word per entry (see the notes above for every formula).')
    w('enum pgl_uniform_type {')
    for m, p, c in UNIF_MAP:
        if m in used_types:
            w('    %-20s // %s: %s' % (p + ',', m, c))
    w('};')
    w('')
    w('struct pgl_uniform {')
    w('    uint32_t type;   // enum pgl_uniform_type')
    w('    uint32_t data;')
    w('};')
    w('')
    w('// P0/P1 "data": low 24 bits are config bits OR-ed into the state address; the top')
    w('// 8 bits are Mesa\'s texture/sampler unit index (v3d_unit_data_create()), not sent.')
    w('#define PGL_U_DATA_BITS(d)  ((d) & 0xffffffu)')
    w('')

    names = {}
    for vi, v in enumerate(VARIANTS):
        lv = v.lower()
        p = md['pipelines'][v]
        vs_src, fs_src = VARIANT_SRC[v]
        w('// ' + '=' * 76)
        w('// Variant %s (%s + %s)' % (v, vs_src, fs_src))
        w('// ' + '=' * 76)
        for short, stage in STAGES:
            s = p[stage]
            texts = check_disasm(v, stage, s, dis)
            arr = 'pgl_%s_%s_code' % (lv, short)
            names[(v, short, 'code')] = (arr, len(s['qpu']))
            pd = s['prog_data']
            extra = ''
            if short in ('vs', 'cs'):
                extra = ', vpm_input_size %s, vpm_output_size %s' % (s['vs']['vpm_input_size'], s['vs']['vpm_output_size'])
            else:
                extra = ', num_inputs %s, writes_z %s (from_fep %s), disable_ez %s, uses_center_w %s' % (
                    s['fs']['num_inputs'], s['fs']['writes_z'], s['fs']['writes_z_from_fep'],
                    s['fs']['disable_ez'], s['fs']['uses_center_w'])
            w('// %s: Mesa %s prog %d, threads %s, single_seg %s%s' %
              (short.upper(), stage, s['prog'], pd['threads'], pd['single_seg'], extra))
            w('static const uint64_t %s[%d] = {' % (arr, len(s['qpu'])))
            for q, t in zip(s['qpu'], texts):
                w('    0x%016xull,  // %s' % (q, t))
            w('};')
            w('')
        for short, stage in STAGES:
            s = p[stage]
            arr = 'pgl_%s_%s_unif' % (lv, short)
            names[(v, short, 'unif')] = (arr, len(s['unif']))
            if not s['unif']:
                w('// %s reads no uniforms' % short.upper())
                names[(v, short, 'unif')] = ('0', 0)
                w('')
                continue
            w('static const struct pgl_uniform %s[%d] = {' % (arr, len(s['unif'])))
            for k, (e, n, dd) in enumerate(s['unif']):
                if n == 'QUNIFORM_CONSTANT':
                    note = 'constant 0x%08x (%g)' % (dd, f32(dd)) if dd > 0xffff else 'constant %d' % dd
                    if dd == 0xffffff84:
                        note = 'constant 0xffffff84: TLB config word for the FEP Z write (tlbu)'
                elif n in ('QUNIFORM_TMU_CONFIG_P0', 'QUNIFORM_TMU_CONFIG_P1'):
                    note = '%s unit %d, bits 0x%x' % (n, dd >> 24, dd & 0xffffff)
                else:
                    note = n
                w('    { %-18s 0x%08x },  // [%d] %s' % (UNIF_TO_PGL[n] + ',', dd, k, note))
            w('};')
            w('')
        # shader record
        rec = cl['records'][vi]
        w('// GL_SHADER_STATE_RECORD exactly as v3dv packed it for this pipeline (addresses')
        w('// left out: default attribute values, code and uniform stream addresses).')
        w('static const struct V3D42_GL_SHADER_STATE_RECORD pgl_%s_shader_record = {' % lv)
        o.extend(record_initializer(rec['main'], '    '))
        w('};')
        w('')
        offs = attr_offsets(rec)
        w('// GL_SHADER_STATE_ATTRIBUTE_RECORDs, in order (GL_SHADER_STATE "number of')
        w('// attribute arrays" = %d). .address = vertex buffer address + pgl_%s_attr_offset[i].' % (len(rec['attrs']), lv))
        w('static const struct V3D42_GL_SHADER_STATE_ATTRIBUTE_RECORD pgl_%s_attrs[%d] = {' % (lv, len(rec['attrs'])))
        for a_ in rec['attrs']:
            w('    {')
            o.extend(record_initializer(a_, '        ', fix=attr_fix))
            w('    },')
        w('};')
        w('static const uint32_t pgl_%s_attr_offset[%d] = { %s };' % (lv, len(offs), ', '.join(str(x) for x in offs)))
        w('')

    w('enum pgl_variant {')
    for v in VARIANTS:
        w('    PGL_VARIANT_%s,' % v)
    w('    PGL_NUM_VARIANTS')
    w('};')
    w('')
    w('struct pgl_shader_variant {')
    w('    const char *name;')
    w('    const uint64_t *vs_code, *cs_code, *fs_code;          // CS = binning (coordinate) shader')
    w('    uint32_t vs_len, cs_len, fs_len;                      // in 64-bit instructions')
    w('    const struct pgl_uniform *vs_unif, *cs_unif, *fs_unif;')
    w('    uint32_t vs_unif_count, cs_unif_count, fs_unif_count;')
    w('    const struct V3D42_GL_SHADER_STATE_RECORD *record;')
    w('    const struct V3D42_GL_SHADER_STATE_ATTRIBUTE_RECORD *attrs;')
    w('    const uint32_t *attr_offset;')
    w('    uint32_t num_attrs;')
    w('};')
    w('')
    w('static const struct pgl_shader_variant pgl_variants[PGL_NUM_VARIANTS] = {')
    for vi, v in enumerate(VARIANTS):
        lv = v.lower()
        g = lambda sh, kind: names[(v, sh, kind)]
        w('    [PGL_VARIANT_%s] = {' % v)
        w('        .name = "%s",' % v)
        w('        .vs_code = %s, .cs_code = %s, .fs_code = %s,' % (g('vs', 'code')[0], g('cs', 'code')[0], g('fs', 'code')[0]))
        w('        .vs_len = %d, .cs_len = %d, .fs_len = %d,' % (g('vs', 'code')[1], g('cs', 'code')[1], g('fs', 'code')[1]))
        w('        .vs_unif = %s, .cs_unif = %s, .fs_unif = %s,' % (g('vs', 'unif')[0], g('cs', 'unif')[0], g('fs', 'unif')[0]))
        w('        .vs_unif_count = %d, .cs_unif_count = %d, .fs_unif_count = %d,' % (g('vs', 'unif')[1], g('cs', 'unif')[1], g('fs', 'unif')[1]))
        w('        .record = &pgl_%s_shader_record,' % lv)
        w('        .attrs = pgl_%s_attrs, .attr_offset = pgl_%s_attr_offset, .num_attrs = %d,' % (lv, lv, len(cl['records'][vi]['attrs'])))
        w('    },')
    w('};')
    w('')
    w('#endif')
    w('')
    open(a.out, 'w', newline='\n', encoding='utf-8').write('\n'.join(o))
    print('wrote', a.out)


# --------------------------------------------------------------------------
# the notes block

def fmt_fields(dec, skip_zero_pad=True):
    out = []
    for name, val, note, ftype in dec:
        if name == 'Pad':
            continue
        if isinstance(val, float):
            s = '%g' % val
        elif ftype == 'address':
            s = '0x%08x' % val
        else:
            s = str(val)
        out.append('%s = %s%s' % (safe_name(name), s, (' (%s)' % note) if note else ''))
    return out


def pk_fields(pk, name):
    for n, f in pk:
        if n == name:
            return f
    return None


def fmt_packet(n, f):
    if not f:
        return n
    parts = []
    for k, v in f.items():
        if isinstance(v, tuple):
            continue
        parts.append('%s=%s' % (safe_name(k), ('%g' % v) if isinstance(v, float) else v))
    return n + ' ' + ', '.join(parts)


def notes(w, md, cl, tex_dec, samp_dec, slices, image, tex_addr, samp_addr, tex_base, ts, draws, tail):
    L = lambda s='': w('//' + (' ' + s if s else ''))
    L('=' * 78)
    L('NOTES (all Mesa paths relative to the Mesa tree; v3dv = src/broadcom/vulkan)')
    L('=' * 78)
    L()
    L('1. UNIFORMS. v3dv writes each stage\'s stream in v3dv_uniforms.c:')
    L('   v3dv_write_uniforms_wg_offsets(), looping i over prog_data->uniforms.count and')
    L('   switching on contents[i] with data = uniforms.data[i]. The compiler fixed the order')
    L('   (the order the QPU code consumes them: ldunif/ldunifrf signals and the implicit')
    L('   wrtmuc reads of TMU config words). Stream base must be 4-byte aligned; v3dv also')
    L('   reserves one extra word after the last uniform because "The hardware always')
    L('   pre-fetches the next uniform (also when there aren\'t any)".')
    L('   - PGL_U_CONSTANT:    "cl_aligned_u32(&uniforms, data);"  (VS/CS: VPM offsets 0..9,')
    L('     FS ATEST: 0x3f2a7efa = 0.666f and 0xffffff84 = TLB config for the Z write, see 3.).')
    L('   - PGL_U_VP_X_SCALE:  "cl_aligned_f(&uniforms, dynamic->viewport.scale[0][0] *')
    L('                          devinfo->clipper_xy_granularity);"')
    L('   - PGL_U_VP_Y_SCALE:  same with scale[0][1].  clipper_xy_granularity = 256.0f on 4.2')
    L('     (src/broadcom/common/v3d_device_info.c). v3dvx_cmd_buffer.c')
    L('     v3dX(viewport_compute_xform)(): "scale[0] = half_width; scale[1] = half_height;')
    L('     scale[2] = (f - n); translate[2] = n;" with half_width = 0.5f * viewport->width.')
    L('     So X = width/2*256, Y = +height/2*256 (positive: Vulkan clip space is y-down;')
    L('     gallium GL uses -height/2). 320x240 -> 0x47200000 (40960.0), 0x46f00000 (30720.0).')
    L('   - PGL_U_VP_Z_SCALE:  v3dv_cmd_buffer_state_get_viewport_z_xform(): s = scale[2] =')
    L('     maxDepth - minDepth (x0.5 only for negative_one_to_one; 4.2 clamps |s| to >=')
    L('     0.0005). PGL_U_VP_Z_OFFSET: t = translate[2] = minDepth. [0,1] -> 1.0f, 0.0f.')
    L('     These are the same numbers as CLIPPER_XY_SCALING (half size * 256) and')
    L('     CLIPPER_Z_SCALE_AND_OFFSET; VIEWPORT_OFFSET fine_x/y = translate[0]/[1] =')
    L('     x + width/2, y + height/2.')
    L('   - PGL_U_TMU_P0 (write_tmu_p0()): "cl_aligned_u32(uniforms, state_reloc.bo->offset +')
    L('     state_reloc.offset + v3d_unit_data_get_offset(data));" i.e. word =')
    L('     TEXTURE_SHADER_STATE address + (data & 0xffffff). TMU Config Parameter 0')
    L('     (v3d_packet.xml): "Texture state address" 32 bits @0 overlapped by "Return words')
    L('     of texture data" 4 bits @0 -> the state must be at least 16-byte aligned; v3dv')
    L('     keeps it 32-byte aligned (descriptor BO, cl_aligned_packet_length(...,32)).')
    L('     data = 0xf here: return all 4 words (src/broadcom/compiler/v3d_tex.c:')
    L('     "p0_unpacked.return_words_of_texture_data = output_type_32_bit ?')
    L('     (components_read & 0xf): (components_read & 0x3);").')
    L('   - PGL_U_TMU_P1 (write_tmu_p1()): "cl_aligned_u32(uniforms,')
    L('     sampler_state_reloc.bo->offset + sampler_state_reloc.offset + p1_packed);" with')
    L('     p1_packed = data & 0xffffff (plus the unnormalized-coords bit for such samplers).')
    L('     TMU Config Parameter 1: bit0 "Output Type 32-bit", bit1 "Unnormalized')
    L('     coordinates", bit2 "Per-pixel mask enable". data = 0x5 here: YES, P1 carries')
    L('     output_type_32_bit = 1 (compiler: "output_type_32_bit = (c->key->sampler_is_32b &')
    L('     (1 << sampler_idx))"; v3dv picks 32-bit returns for a highp (non-RelaxedPrecision)')
    L('     sampler; a mediump sampler would give 16-bit returns, data bit0 = 0 and only 2')
    L('     return words) and per_pixel_mask_enable = 1. Sampler state: >= 8-byte aligned by')
    L('     the field layout; v3dv uses 32.')
    L('   Captured: texture state @0x%08x, sampler state @0x%08x (= +32: v3dvx_descriptor_set.c' % (tex_addr, samp_addr))
    L('   combined_image_sampler_sampler_state_offset() = texture offset +')
    L('   cl_aligned_packet_length(TEXTURE_SHADER_STATE, 32)); P0 = 0x%08x, P1 = 0x%08x.' %
      (tex_addr + 0xf, samp_addr + 5))
    L()
    L('2. TEXTURE_SHADER_STATE for the 64x64 RGBA8 7-level texture (v3dvx_image.c')
    L('   pack_texture_shader_state_helper(); %d bytes packed, V3D42_TEXTURE_SHADER_STATE):' % len(ts['bytes']))
    for s in fmt_fields(tex_dec):
        L('     ' + s)
    L('   raw: ' + ts['bytes'].hex())
    L('   texture_base_pointer = BO address + v3dv_layer_offset(image, 0, layer, plane) =')
    L('   mem_offset + slices[0].offset: it points at LEVEL 0 (the largest), which is stored')
    L('   LAST; smaller levels live below it at the offsets below and the TMU derives them')
    L('   itself from base/size/tiling rules, so the BO layout must match Mesa exactly.')
    L('   Its low 6 bits hold flip/sRGB/AHDR/border flags -> base must be 64-byte aligned')
    L('   (v3dv_image.c: "Texture Base Address needs to be 64-byte aligned").')
    L('   Here base = 0x%08x. level_0_is_strictly_uif / level_0_xor_enable / level_0_ub_pad' % tex_base)
    L('   come from slices[0].tiling and ub_pad; "extended" is set whenever level 0 is UIF.')
    L('   swizzle_*: v3d_translate_pipe_swizzle() of the format swizzle (2..5 = R,G,B,A).')
    L('   max_level = base_mip_level + level_count - 1; image_width/height = level-0 size.')
    L()
    L('   MIP LAYOUT (v3dv_image.c v3d_setup_plane_slices(), called from v3d_setup_slices();')
    L('   same algorithm as gallium v3d_resource.c v3d_setup_slices()). cpp 4: utile =')
    L('   4x4 px (64 B, v3d_utile_width/height()), UIF block = 2x2 utiles = 8x8 px (256 B).')
    L('   Levels are walked from smallest to largest, offsets increasing. Per level:')
    L('     level_w/h = slice w/h for levels 0,1; for i >= 2 the POT-padded size')
    L('       u_minify(pot_width, i) (pot from level 1, v3d_get_dimension_mpad());')
    L('     if (level_w <= utile_w || level_h <= utile_h) -> LINEARTILE, align to utile;')
    L('     else if (level_w <= uif_block_w)             -> UBLINEAR_1_COLUMN, align to UIF block;')
    L('     else if (level_w <= 2 * uif_block_w)         -> UBLINEAR_2_COLUMN, align w to 2 blocks;')
    L('     else -> UIF: w aligned to 4 UIF blocks, h to 1 block, + ub_pad rows')
    L('          (v3d_get_ub_pad()); UIF_XOR if padded height in blocks is a multiple of')
    L('          V3D_PAGE_CACHE_SIZE / V3D_UIFBLOCK_ROW_SIZE, else UIF_NO_XOR.')
    L('     stride = level_w * cpp; size = level_h * stride; level 1 is page (4 KiB)')
    L('     aligned if level_w > 4 UIF blocks and level_h > PAGE_CACHE_MINUS_1_5_UB_ROWS')
    L('     blocks; finally every offset is shifted so level 0 starts 4096-aligned')
    L('     ("align_offset = align(slices[0].offset, alignment) - slices[0].offset").')
    L('   Tiling enum (src/broadcom/common/v3d_tiling.h): 0 RASTER, 1 LINEARTILE,')
    L('   2 UBLINEAR_1_COLUMN, 3 UBLINEAR_2_COLUMN, 4 UIF_NO_XOR, 5 UIF_XOR.')
    tn = {0: 'RASTER', 1: 'LINEARTILE', 2: 'UBLINEAR_1_COLUMN', 3: 'UBLINEAR_2_COLUMN', 4: 'UIF_NO_XOR', 5: 'UIF_XOR'}
    L('   Captured (image plane size %d, alignment %d; level 0 at base):' % (image['plane_size'], image['alignment']))
    L('     level  size   tiling             offset  stride  padded_h  bytes  ub_pad')
    for s in slices:
        L('     %-5d  %-5s  %-17s  %6d  %6d  %8d  %5d  %d' % (
            s['level'], '%dx%d' % (s['width'], s['height']), tn[s['tiling']], s['offset'],
            s['stride'], s['padded_height'], s['size'], s['ub_pad']))
    L('   To fill a level, mirror src/broadcom/common/v3d_tiling.c v3d_store_tiled_image()')
    L('   (-> v3d_get_lt_pixel_offset(), v3d_get_ublinear_pixel_offset(),')
    L('   v3d_get_uif_no_xor_pixel_offset()/..._xor_...) with that level\'s tiling, stride')
    L('   and padded_height; v3dv does it in v3dv_host_copy.c. RGBA8 texel bytes are R,G,B,A.')
    L()
    L('   SAMPLER_STATE (v3dvx_device.c v3dX(pack_sampler_state)(); 24 bytes):')
    for s in fmt_fields(samp_dec):
        L('     ' + s)
    L('   raw: ' + md['sampler'].hex())
    L('   "s.max_level_of_detail = MIN2(MAX2(0, pCreateInfo->maxLod), 15);" (u4.8, so 15),')
    L('   mip/min/mag_filter_nearest straight from the VkSamplerCreateInfo, wrap REPEAT = 0,')
    L('   depth_compare_function = NEVER when compare is off, border 0000 (transparent black).')
    L()
    # packets
    d0, d1, d2, d3 = draws
    L('3. PER-DRAW PACKETS (binner CL, decoded from pgl_v3dv_cl_dump.txt).')
    L('   First draw after START_TILE_BINNING (TEX):')
    for n, f in d0:
        L('     ' + fmt_packet(n, f))
    for nm, d in (('TEX_ATEST', d1), ('COLOR', d2), ('TEX_BLEND', d3)):
        L('   %s draw re-emits only:' % nm)
        for n, f in d:
            L('     ' + fmt_packet(n, f))
    L('   then: ' + ', '.join(n for n, _ in tail))
    L('   - CFG_BITS: v3dvx_cmd_buffer.c v3dX(cmd_buffer_emit_configuration_bits)():')
    L('     "config.z_updates_enable = dyn->ds.depth.write_enable; config.depth_test_function')
    L('     = dyn->ds.depth.compare_op;" -> VkCompareOp is used AS the V3D compare function')
    L('     (V3D_COMPARE_FUNC_NEVER..ALWAYS = 0..7 = VK_COMPARE_OP_NEVER..ALWAYS; LEQUAL = 3).')
    L('     "config.early_z_enable = enable_ez; config.early_z_updates_enable =')
    L('     config.early_z_enable && cmd_buffer->state.z_updates_enable;" where enable_ez comes')
    L('     from cmd_buffer_update_ez_state(): depth test on and LESS/LEQUAL (or GREATER/')
    L('     GEQUAL) consistently for the whole job; v3dv_pipeline.c v3dv_compute_ez_state()')
    L('     disables it for stencil or an FS that writes Z other than "from FEP". clockwise_')
    L('     primitives = (front_face == VK_FRONT_FACE_COUNTER_CLOCKWISE) ("Seems like the')
    L('     hardware is backwards"); enable_forward/reverse_facing = !(cull & FRONT/BACK).')
    L('     blend_enable = pipeline->blend.enables != 0. direct3d_provoking_vertex = 1')
    L('     (first vertex; GL uses last - matters only for flat shading, unused here).')
    L('   - TEX_ATEST: with a discard the compiler cannot promote the FS to early fragment')
    L('     tests (compiler/nir_to_vir.c: "early_fragment_tests = !uses_discard ||')
    L('     fs_key->can_earlyz_with_discard", which v3dv never sets), so "has_z_write = (!c->s->')
    L('     info.fs.early_fragment_tests || c->reads_z)" makes it write Z itself: writes_z = 1,')
    L('     writes_z_from_fep = 1 (TLB_V42_DEPTH_TYPE_INVARIANT: the hardware stores the')
    L('     rasterised FEP Z, the register value written is ignored), disable_ez = 1. Its record')
    L('     has fragment_shader_does_z_writes = 1 and turn_off_early_z_test = 1 while CFG_BITS')
    L('     keeps early_z_enable = 1 (v3dv_compute_ez_state() only disables EZ for Z writes NOT')
    L('     from FEP; the record bit turns EZ off for this shader). In the code: "setmsf" is the')
    L('     discard, "mov tlbu, rf5" + config uniform 0xffffff84 is that Z write (tlbu = TLB')
    L('     write taking its config from the uniform stream; 0xff bytes = no further specs).')
    L('     pack_shader_state_record(): "Must be set if the shader modifies Z, discards, or')
    L('     modifies the sample mask".')
    L('   - Blend (v3dvx_pipeline.c pack_blend(), emitted only while a blending pipeline is')
    L('     bound): BLEND_ENABLES mask = 1 << rt, BLEND_CFG per RT; blend_factor() returns the')
    L('     VkBlendFactor value unchanged for ZERO..ONE_MINUS_SRC_ALPHA, SRC_ALPHA_SATURATE and')
    L('     the CONSTANT ones (V3D_BLEND_FACTOR_* == VK_BLEND_FACTOR_* numerically: SRC_ALPHA 6,')
    L('     INV_SRC_ALPHA 7, ONE 1, ZERO 0, DST_COLOR 4 ...); DST_ALPHA/ONE_MINUS_DST_ALPHA become')
    L('     ONE/ZERO if the RT has no alpha. color_blend_mode = VkBlendOp (ADD = 0).')
    L('     COLOR_WRITE_MASKS (v3dvx_cmd_buffer.c v3dX(cmd_buffer_emit_color_write_mask)()):')
    L('     "color_write_mask = ~v3dv_dyn->color_write_enable | pipeline->blend.color_write_masks;"')
    L('     masked to 0xffff on 4.2; pack_blend() puts "(~b_state->write_mask & 0xf) << (4 * i)"')
    L('     and color_write_enable has 4 bits per existing RT, so one RGBA RT gives 0xfff0')
    L('     (= 65520): a set bit = channel DISABLED, RTs 1..3 all disabled.')
    L('     SAMPLE_STATE mask = 0xf (single-sample: "The hardware requires this to be 0xf or')
    L('     0x0"), coverage 1.0.')
    L('   - Per draw v3dv re-emits VCM_CACHE_SIZE, GL_SHADER_STATE (new record with new')
    L('     uniform stream addresses), CFG_BITS, ZERO_ALL_{FLAT_SHADE,NON_PERSPECTIVE,')
    L('     CENTROID}_FLAGS (no flat/noperspective/centroid varyings; all FS inputs smooth),')
    L('     POINT_SIZE, SAMPLE_STATE, COLOR_WRITE_MASKS (+ BLEND_* when blending). CLIP_WINDOW,')
    L('     CLIPPER_*, VIEWPORT_OFFSET, OCCLUSION_QUERY_COUNTER and LINE_WIDTH only once')
    L('     (dynamic state not dirty). No TMU/L2T cache packets appear in the CLs for')
    L('     sampling (job tmu_dirty_rcl stays 0: these FS only read textures). Texture data')
    L('     written by the CPU reaches the TMU because the Linux kernel invalidates the GPU')
    L('     caches before each job (drm/v3d v3d_gem.c v3d_invalidate_caches(), which our')
    L('     v3d.c invalidate_caches() mirrors) - keep doing that after texture uploads.')
    L('   - GL_SHADER_STATE "number of attribute arrays" = attribute records that follow')
    L('     (only attributes the VS reads: COLOR has 2). The record must be 32-byte aligned')
    L('     (v3dv_cl_ensure_space(..., 32)) since the packet keeps the count in low bits.')
    L('   - Attribute records (v3dvx_pipeline.c pack_shader_state_attribute_record() +')
    L('     v3dvx_cmd_buffer.c v3dX(cmd_buffer_emit_gl_shader_state)()):')
    L('       "attr.vec_size = desc->nr_channels & 3;"  (vec4 -> 0!)')
    L('       "attr.signed_int_type = (desc->channel[0].type == UTIL_FORMAT_TYPE_SIGNED);')
    L('        attr.normalized_int_type = desc->channel[0].normalized;')
    L('        attr.read_as_int_uint = desc->channel[0].pure_integer;"')
    L('       attr.type = get_attr_type(): 32-bit float -> ATTRIBUTE_FLOAT (2), 16-bit float')
    L('       -> HALF_FLOAT (1), 8-bit (u)int -> BYTE (4), 16 -> SHORT (5), 32 -> INT (6),')
    L('       10 -> INT2_10_10_10 (7). For a future unorm8 colour (VK_FORMAT_R8G8B8A8_UNORM):')
    L('       vec_size 0 (4), type 4 (BYTE), signed 0, normalized 1, read_as_int_uint 0; the')
    L('       shader is unchanged (the VPM receives floats either way).')
    L('       number_of_values_read_by_{coordinate,vertex}_shader = prog_data vattr_sizes[];')
    L('       stride = binding stride; "attr.maximum_index = attr.stride == 0 ? 1u :')
    L('       MIN2(0xffffffu, c_vb->size / attr.stride);" (vertices in the bound buffer).')
    L('       GFXH-930: the CS must read at least one attribute (pos does here).')
    L('   - Default attribute values (v3dvx_pipeline.c create_default_attribute_values()):')
    L('     16 x vec4 (0, 0, 0, 1.0f) (w = integer 1 for integer formats); v3dv uses one')
    L('     device-wide BO for float-only pipelines. Same as our tri_setup().')
    L('   - VCM_CACHE_SIZE 4/4 and VPM segment sizes come from v3d_compute_vpm_config()')
    L('     (src/broadcom/compiler/vir.c) via pipeline->vpm_cfg{,_bin}; As = 1, Ve = 0 here.')
    L()
    # RCL
    L('4. DEPTH BUFFER in the RCL (v3dvx_cmd_buffer.c v3dX(cmd_buffer_emit_render_pass_rcl)()')
    L('   and set_rcl_early_z_config()):')
    for n in ('TILE_RENDERING_MODE_CFG_COMMON', 'TILE_RENDERING_MODE_CFG_ZS_CLEAR_VALUES'):
        L('     ' + fmt_packet(n, pk_fields(cl['rcl'], n)))
    clears = [f for n, f in cl['rcl'] if n == 'CLEAR']
    L('     ' + fmt_packet('CLEAR', clears[0] if clears else {}))
    L('   internal_depth_type = v3dX(get_internal_depth_type)(D24S8) = depth_24 (1); D32_SFLOAT')
    L('   would be depth_32f (0). early_z_disable = 0 and direction LT/LE (0) because the job\'s')
    L('   first EZ-enabled draw used LEQUAL (job->first_ez_state); GREATER/GEQUAL -> GT/GE;')
    L('   no EZ draws -> early_z_disable = 1 (the tri job). early_depth_stencil_clear = 1')
    L('   because depth is cleared and not stored and stencil is neither loaded nor stored')
    L('   ("do_early_zs_clear = needs_depth_clear && !needs_depth_store") - and then the')
    L('   per-tile CLEAR packet has clear_z_stencil_buffer = 0 ("If we enabled early Z/S')
    L('   clear, then we can\'t emit any Clear Tile Buffers" for Z/S). Z clear value 1.0f.')
    L('   With depth DONT_CARE the RCL has no Z/S load or store at all: the Z buffer lives')
    L('   only in the tile buffer - no depth BO is needed unless it must persist across jobs.')
    L('   The generic tile list is the same as tri\'s (RT0 raster store with R/B swap):')
    for n, f in cl['gen']:
        L('     ' + fmt_packet(n, f))
    L()


if __name__ == '__main__':
    main()
