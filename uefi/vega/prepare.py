"""Check pinned mobile Picasso microcode and build a GFX902 scratch test.

This tool runs offline and does not load firmware or alter a device.
"""
from pathlib import Path
import argparse
import hashlib
import struct
import subprocess
import tempfile

here = Path(__file__).resolve().parent


def verify(folder):
    for row in (here/'picasso.sha256').read_text().splitlines():
        expected, name = row.split()
        data = (folder/name).read_bytes()
        if hashlib.sha256(data).hexdigest() != expected:
            raise ValueError(f'{name}: unexpected firmware revision or digest')
        size, header, major, minor, ip, rev, version, length, offset, _ = struct.unpack_from('<II4H4I', data)
        if not (len(data) == size and 32 <= header <= offset and
                length and offset + length <= size and (offset | length) % 4 == 0):
            raise ValueError(f'{name}: bad firmware extent')
        print(f'{name}: IP {ip}.{rev}, header {major}.{minor}, version {version}, {length} bytes')


def build(out):
    out.mkdir(parents=True, exist_ok=True)
    obj = out/'triangle.o'
    subprocess.run(['clang','-target','amdgcn-amd-amdhsa','-mcpu=gfx902','-nogpulib',
                    '-O2','-x','cl','-cl-std=CL1.2','-c',here/'triangle.cl','-o',obj],check=True)
    dis = subprocess.check_output(['llvm-objdump','-d',obj], text=True)
    if 's_endpgm' not in dis or 'global_store_dword' not in dis:
        raise ValueError('missing store or end of program')
    (out/'triangle.dis').write_text(dis)
    with tempfile.TemporaryDirectory() as tmp:
        code = Path(tmp)/'code.bin'
        subprocess.run(['llvm-objcopy','-O','binary','--only-section=.text',obj,code],check=True)
        (out/'triangle.bin').write_bytes(code.read_bytes())
        host = Path(tmp)/'check'
        subprocess.run(['clang','-O2',here/'test_triangle.c','-o',host],check=True)
        actual = subprocess.check_output([host])
    # Independent expected image constructed from horizontal spans.
    pixels = [0x10142a]*(320*240)
    for y in range(24,216):
        half = min(160,y-23)
        for x in range(160-half,160+half):
            pixels[y*320+x] = 0x400000 | y<<8 | (x&255)
    expected = struct.pack('<76800I',*pixels)
    if actual != expected:
        raise ValueError('host shader simulation differs from expected spans')
    (out/'expected.xrgb').write_bytes(expected)
    print('Expected SHA-256',hashlib.sha256(expected).hexdigest())
    return expected


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('firmware',type=Path)
    p.add_argument('out',type=Path)
    p.add_argument('--readback',type=Path)
    args = p.parse_args()
    verify(args.firmware)
    expected = build(args.out)
    if args.readback:
        if args.readback.read_bytes() != expected:
            raise SystemExit('scratch pixels differ')
        print('All 76800 scratch pixels match')
