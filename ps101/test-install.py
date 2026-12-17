"""Exercise real FatFs writes and failure paths on a disposable MBR image."""
import argparse, os, struct, subprocess as sp, tempfile, shutil, zlib
from pathlib import Path
from update import validate
ap=argparse.ArgumentParser(description=__doc__)
ap.add_argument("--dashboard",action="store_true",help="Use the Home updater and cart FatFs configuration")
args=ap.parse_args()
os.chdir(Path(__file__).resolve().parent)
os.environ['PATH']=str(Path.home()/'ps101-build/tools/usr/bin')+':/usr/sbin:'+os.environ['PATH']
archive=Path('../../../pinstant')
sd01=Path(os.environ.get('PS101_SD01',archive/'experiments/U01-L04-SD01/out/PINSTANT.BIN'))
sd02=Path(os.environ.get('PS101_SD02',archive/'out/PINSTANT.BIN'))
new=Path('out/quake.pin').read_bytes()
assert validate(sd01.read_bytes())==0xdb98db08 and validate(sd02.read_bytes())==0x55aeec9c
validate(new)
with tempfile.TemporaryDirectory() as tmp:
    root=Path(tmp)
    img=root/'disk'
    part=root/'fat'
    test=root/'installer'
    fat = "out/cartfat" if args.dashboard else "out/updatefat"
    flags = (["-DDASH_INSTALL", "-Ddisk_read=update_read", "-Ddisk_write=update_write",
              "-Ddisk_ioctl=update_ioctl"] if args.dashboard else [])
    sp.run(["cc","-O2",*flags,"-I"+fat,"test-install.c",fat+"/ff.c","-o",test],check=True)
    sectors=196608
    with part.open('wb') as f:f.truncate(sectors*512)
    sp.run(['mkfs.fat','-F','32','-i','00000000',part],check=True)
    for src,name in [(sd02,'PINSTANT.BIN'),(sd01,'PINBACK.BIN')]:
        sp.run(['mcopy','-i',part,src,'::'+name],check=True)
    m=bytearray(512);m[450]=12;m[510:]=b'\x55\xaa'
    struct.pack_into('<II',m,454,2048,sectors)
    def reset():
        with img.open('wb') as f,part.open('rb') as src:
            f.write(m);f.seek(1048576);shutil.copyfileobj(src,f)
    def read(name):
        return sp.check_output(['mtype','-i',str(img)+'@@1048576','::'+name])
    def run(fail=0,crc=0x55aeec9c,conflict=False):
        p=root/'packet'
        p.write_bytes(struct.pack('<4sIII',b'UP01',1,0,crc)+new)
        proc=sp.run([test,img,p,str(fail)],capture_output=True,text=True)
        print(proc.stdout[-90:])
        assert proc.returncode==int(bool(fail) or crc==0 or conflict)
        if conflict:
            assert 'ASSET CONFLICT' in proc.stdout
        return int(proc.stdout.split()[-1])
    reset()
    assert run(crc=0)==0
    # A same-size engine with different contents must never be overwritten.
    other=root/'other'
    other.write_bytes(bytes(Path('out/glquake.arm').stat().st_size))
    sp.run(['mcopy','-i',str(img)+'@@1048576',other,'::GLQUAKE.ARM'],check=True)
    assert run(conflict=True)==0
    assert read('GLQUAKE.ARM')==other.read_bytes()
    reset()
    count=run()
    for checksum in (0,validate(new)):
        command=root/'restart'
        command.write_bytes(struct.pack('<4sIII',b'UP01',2,0,checksum))
        r=sp.run([test,img,command,'0'],capture_output=True,text=True)
        assert r.returncode==int(checksum==0) and r.stdout.endswith('WRITES 0\n')
        assert ('BOOT PAIR VERIFIED' in r.stdout)==bool(checksum)
    assert read('PINSTANT.BIN')==new and read('PINBACK.BIN')==sd02.read_bytes()
    assert read('GLQUAKE.ARM')==Path('out/glquake.arm').read_bytes()
    assert read('PAK0.PAK')==Path('out/PAK0.PAK').read_bytes()
    # Different valid package for the kernel-only path on the simulated card.
    next_image=bytearray(new)
    next_image[-1]^=1
    struct.pack_into('<I',next_image,12,zlib.crc32(next_image[24:]))
    validate(next_image)
    for checksum in (0,validate(new)):
        command=root/'upgrade'
        command.write_bytes(struct.pack('<4sIII',b'UP01',3,0,checksum)+next_image)
        r=sp.run([test,img,command,'0'],capture_output=True,text=True)
        assert r.returncode==int(checksum==0),r.stdout
        if not checksum:assert r.stdout.endswith('WRITES 0\n')
    assert read('PINSTANT.BIN')==next_image and read('PINBACK.BIN')==new
    starter=Path('out/fast.pin').read_bytes()
    core=Path('out/quake.bin').read_bytes()
    name=f'{zlib.crc32(core):08X}.KRN'
    pkt=struct.pack('<4sIII',b'UP01',3,0,validate(next_image))+starter+core
    def fast_write(data,fail=0):
        command.write_bytes(data)
        return sp.run([test,img,command,str(fail)],capture_output=True,text=True)
    bad=fast_write(pkt[:-1]+bytes([pkt[-1]^1]))
    assert bad.returncode==1 and 'CORE CRC' in bad.stdout and bad.stdout.endswith('WRITES 0\n')
    assert fast_write(pkt,900).returncode==1
    assert read('PINSTANT.BIN')==next_image and read('PINBACK.BIN')==new
    res=fast_write(pkt)
    assert res.returncode==0 and 'CORE VERIFIED' in res.stdout,res.stdout
    assert read('PINSTANT.BIN')==starter and read(name)==core and read('PINBACK.BIN')==next_image
    command.write_bytes(struct.pack('<4sIII',b'UP01',0,0,0))
    r=sp.run([test,img,command,'0'],capture_output=True,text=True,check=True)
    assert 'PROBE OK' in r.stdout and r.stdout.endswith('WRITES 0\n')
    assert read('GLQUAKE.ARM')==Path('out/glquake.arm').read_bytes()
    assert read('PAK0.PAK')==Path('out/PAK0.PAK').read_bytes()
    with img.open('rb') as src,(root/'check').open('wb') as dst:
        src.seek(1048576);shutil.copyfileobj(src,dst)
    sp.run(['fsck.fat','-n',root/'check'],check=True)
    for fail in (1,800,20000,count-40,count):
        reset()
        run(fail)
        assert read('PINSTANT.BIN')==sd02.read_bytes()
        if fail==20000:
            run()
            assert read('PAK0.PAK')==Path('out/PAK0.PAK').read_bytes()
    print('PASS wrong CRC, asset conflict, assets, kernel, backup, FAT and interrupted writes')
