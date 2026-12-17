"""Build ARM images next to, never over, the hardware-proven first stage."""
from pathlib import Path
import struct,hashlib,sys
root=Path(__file__).resolve().parents[3]
out=root/'native/pocket'
# A Linux-readable debug record in the appended DTB. It lives only in RAM.
fdt_offset=0x5f8708
report_offset=fdt_offset+76
def metadata(kernel):
    dt=kernel[fdt_offset:]
    fields=list(struct.unpack('>10I',dt[:40]))
    assert fields[0]==0xd00dfeed and fields[1]==len(dt) and fields[2]==56
    assert dt[56:64]==bytes.fromhex('0000000100000000')
    name=b'pinstant,report\0'
    prop=struct.pack('>III',3,512,fields[8])+bytes(512)
    fields[1]+=len(prop)+len(name)
    fields[3]+=len(prop)
    fields[8]+=len(name)
    fields[9]+=len(prop)
    return kernel[:fdt_offset]+struct.pack('>10I',*fields)+dt[40:64]+prop+dt[64:]+name
def pack(kind):
    original=(root/'native/first-boot/restore.boot').read_bytes()
    assert hashlib.sha256(original).hexdigest()=='27ff9316706773feb50871a3aa99727332d3bad50e3f5c446d0681296e5affe0'
    h=bytearray(original[:2048])
    n=struct.unpack_from('<I',h,8)[0]
    linux=original[2048:2048+n]
    blob=(out/(kind+'.bin')).read_bytes()
    if kind!='standalone':
        offset=6<<20
        z=metadata(linux)
        assert len(z)<offset and z[:32]==bytes.fromhex('0000a0e1')*8
        blob=struct.pack('<I',0xea000000+((offset-8)//4))+z[4:].ljust(offset-4,b'\0')+blob
    h[8:12]=struct.pack('<I',len(blob))
    h[576:596]=hashlib.sha1(blob+h[8:12]+bytes(8)).digest()
    img=bytes(h)+blob
    size=(len(img)+4095)&~4095
    assert size<=16<<20
    img=img.ljust(size,b'\0')
    (out/(kind+'.boot')).write_bytes(img)
    print(kind,len(img),hashlib.sha256(img).hexdigest())
if __name__=='__main__':pack(sys.argv[1])
