#!/usr/bin/env python3
"""mkpkg.py - make test packages for the storage host test (GPL-2.0-or-later).

Writes a game folder as tar (ustar) compressed with zstd. Uses the
`zstandard` module when present, else a stored (raw-block) zstd frame, which
every zstd decoder accepts.

  mkpkg.py <out.tar.zst> <id> <version> [--tamper] [--unsafe] [--plain] [--engine] [--engine-game]
                                         [--engine-saver] [--bridge[-elf|-entry|-perms|-noscript]] [--perms]
"""
import hashlib, io, json, struct, sys, tarfile


def zstd_store(data: bytes) -> bytes:
    out = bytearray(struct.pack('<I', 0xFD2FB528))
    out += bytes([0x00, 7 << 3])          # FHD: no FCS/checksum/dict; window 128 KB
    blk = 128 * 1024
    pos = 0
    while True:
        chunk = data[pos:pos + blk]
        pos += len(chunk)
        last = 1 if pos >= len(data) else 0
        hdr = (len(chunk) << 3) | (0 << 1) | last
        out += struct.pack('<I', hdr)[:3] + chunk
        if last:
            break
    return bytes(out)


def zstd(data: bytes) -> bytes:
    try:
        import zstandard
        return zstandard.ZstdCompressor(level=19).compress(data)
    except ImportError:
        return zstd_store(data)


def png(w, h, rgba):
    import zlib
    raw = b''.join(b'\x00' + bytes(rgba) * w for _ in range(h))

    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b''))


def main():
    out, gid, ver = sys.argv[1], sys.argv[2], int(sys.argv[3])
    flags = set(sys.argv[4:])
    files = {
        'game.elf': b'\x7fELF' + bytes(range(256)) * 40,
        'data/level1.dat': b'level one ' * 1000,
        'media/icon.png': png(4, 3, (0x11, 0x22, 0x33, 0x80)),
    }
    manifest = {
        'id': gid, 'title': 'Test ' + gid, 'version': ver, 'version_name': '1.%d' % ver,
        'sdk_api': 1, 'entry': 'game.elf',
        'creator': {'id': 'tester', 'name': 'Tester é'},
        'media': {'icon': 'media/icon.png', 'banner': 'media/missing.png'},
        'category': 'Puzzle', 'age_rating': {'system': 'PEGI', 'value': 3},
        'description': 'A "test" game\nline 2',
        'links': [{'type': 'source', 'url': 'https://example.org/src'}],
        'files': [{'path': p, 'size': len(d), 'sha256': hashlib.sha256(d).hexdigest()}
                  for p, d in files.items()],
    }
    if '--engine' in flags:                     # 6d engine providing "testfmt"
        manifest['type'] = 'engine'
        manifest['provides'] = [{'format': 'testfmt', 'name': 'Test format', 'format_api': 1}]
    if '--engine-saver' in flags:               # a data-only screensaver run by a "testfmt" engine
        manifest['type'] = 'app'
        manifest['category'] = 'Screen savers'
        manifest.pop('entry', None)
        manifest['requires'] = {'format': 'testfmt'}
        manifest['content'] = ['shader/shader.pshd']
        del files['game.elf']
        files['shader/shader.pshd'] = b'PSHD' + bytes(64)
        manifest['files'] = [{'path': p, 'size': len(d), 'sha256': hashlib.sha256(d).hexdigest()}
                             for p, d in files.items()]
    if '--engine-game' in flags:                # 6d game run by a "testfmt" engine
        del files['game.elf']
        files['rom.bin'] = b'ROM' * 100
        del manifest['entry']
        manifest['requires'] = {'format': 'testfmt'}
        manifest['content'] = ['rom.bin']
        manifest['files'] = [{'path': p, 'size': len(d), 'sha256': hashlib.sha256(d).hexdigest()}
                             for p, d in files.items()]
    if any(f.startswith('--bridge') for f in flags):   # a store bridge: a script, a manifest and art
        files = {'bridge.lua': b'-- test bridge\n', 'media/icon.png': png(4, 3, (0x11, 0x22, 0x33, 0x80)), 'LICENSE': b'MIT\n'}
        manifest = {'id': gid, 'type': 'bridge', 'title': 'Bridge ' + gid, 'version': ver, 'version_name': '1.%d' % ver,
                    'creator': {'id': 'tester', 'name': 'Tester'}, 'description': 'A test bridge', 'license': 'MIT',
                    'media': {'icon': 'media/icon.png'},
                    'bridge': {'api': 1, 'script': 'bridge.lua', 'delivers': ['data'], 'formats': ['testfmt'],
                               'id_prefix': 'bridged.test', 'hosts': [], 'folders': ['games']}}
        if '--bridge-elf' in flags:             # a program inside a bridge
            files['helper.elf'] = b'\x7fELF' + bytes(64)
        if '--bridge-entry' in flags:           # a bridge that asks to be started
            manifest['entry'] = 'bridge.lua'
        if '--bridge-perms' in flags:
            manifest['permissions'] = ['net']
        if '--bridge-noscript' in flags:
            del files['bridge.lua']
        manifest['files'] = [{'path': p, 'size': len(d), 'sha256': hashlib.sha256(d).hexdigest()}
                             for p, d in files.items()]
    if '--perms' in flags:
        manifest['permissions'] = ['net']
    if '--tamper' in flags:
        files['data/level1.dat'] = b'LEVEL ONE ' * 1000
    if '--unsafe' in flags:
        files['../escape.txt'] = b'x'
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode='w', format=tarfile.USTAR_FORMAT) as tf:
        def add(name, data):
            ti = tarfile.TarInfo(name)
            ti.size = len(data)
            tf.addfile(ti, io.BytesIO(data))
        d = tarfile.TarInfo('data'); d.type = tarfile.DIRTYPE; tf.addfile(d)
        for p, data in files.items():
            add(p, data)
        add('manifest.json', json.dumps(manifest, indent=1).encode())
    raw = buf.getvalue()
    open(out, 'wb').write(raw if '--plain' in flags else zstd(raw))


if __name__ == '__main__':
    main()
