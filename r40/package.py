from pathlib import Path
import hashlib,struct
root=Path(__file__).resolve().parents[2]
out=root/'native'
with (root/'goodluckOS/R40-Gecko-panel1.img').open('rb') as f:
    f.seek(84<<20)
    orig=f.read(7<<20)
head=bytearray(orig[:2048])
assert head[:8]==b'ANDROID!'
n,addr,rd,_,second,_,tags,page=struct.unpack_from('<8I',head,8)
assert (addr,rd,second,tags,page)==(0x40008000,0,0,0x40000100,2048)
def digest(b):return hashlib.sha1(b+struct.pack('<III',len(b),0,0)).digest()
linux=orig[2048:2048+n]
assert head[576:596]==digest(linux)
assert linux[:32]==bytes.fromhex('0000a0e1')*8
off=6<<20
assert n<=off
assert linux[0x5f8708:0x5f870c]==bytes.fromhex('d00dfeed')
assert len(linux)==0x5f8708+int.from_bytes(linux[0x5f870c:0x5f8710],'big')
for name in ['test','standalone']:
    b=(out/(name+'.bin')).read_bytes()
    if name=='test':
        jump=struct.pack('<I',0xea000000|((off-8)//4))
        b=jump+linux[4:].ljust(off-4,b'\0')+b
        assert b[4:n]==linux[4:]
    struct.pack_into('<I',head,8,len(b))
    head[576:596]=digest(b)
    img=bytes(head)+b
    assert len(img)<len(orig)
    if name=='test':
        size=(len(img)+4095)&~4095
        img+=orig[len(img):size]
        (out/'restore.boot').write_bytes(orig[:size])
    else:img+=bytes(-len(img)%2048)
    (out/(name+'.boot')).write_bytes(img)
    print(name,len(img),hashlib.sha256(img).hexdigest())
