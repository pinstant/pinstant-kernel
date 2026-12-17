"""Starline: original NROM-128 cartridge. Public domain (CC0)."""
from pathlib import Path
out=Path(__file__).resolve().parents[3]/'native/pocket'
code=bytearray()
labels={}
refs=[]
def emit(*v):
    for x in v:
        if isinstance(x,int):code.append(x)
        elif x.startswith('@'):refs.append((len(code),x));code.append(0)
        else:refs.append((len(code),x));code.extend([0,0])
def label(n):labels[n]=0xc000+len(code)
def store(a,v):emit(0xa9,v,0x8d,a&255,a>>8)
def ppu(a):store(0x2006,a>>8);store(0x2006,a&255)
def wait(n):
    label(n);emit(0x2c,2,32,0x10,'@'+n)
# Reset with the PPU and interrupts off. Two vblanks, OAM hidden.
label('reset')
emit(0x78,0xd8,0xa2,255,0x9a,0xe8,0x8e,0,32,0x8e,1,32)
store(0x4017,64);store(0x4010,0)
wait('wait1')
emit(0xa9,255,0xa2,0)
label('hide');emit(0x9d,0,2,0xe8,0xd0,'@hide')
wait('wait2')
ppu(0x3f00);emit(0xa2,0)
label('pal');emit(0xbd,'palette',0x8d,7,32,0xe8,0xe0,32,0xd0,'@pal')
ppu(0x2000)
emit(0xa0,4,0xa2,0,0xa9,0)
label('blank');emit(0x8d,7,32,0xe8,0xd0,'@blank',0x88,0xd0,'@blank')
for i in range(44):
    ppu(0x2000+(3+(13*i+3*i*i)%25)*32+((i*17+i//4*3)%32));store(0x2007,5+i%2)
def text(x,y,s):
    ppu(0x2000+y*32+x)
    for c in s:store(0x2007,chars.index(c)+17 if c!=' ' else 0)
chars='STARLINE'
text(3,2,'STARLINE')
for i in range(3):
    store(0x20c+4*i,15);store(0x20d+4*i,7);store(0x20e+4*i,0);store(0x20f+4*i,216-8*i)
for i,(y,t,c,x) in enumerate([(204,1,0,124),(35,2,1,120),(98,3,2,44)]):
    for j,val in enumerate([y,t,c,x]):store(0x200+4*i+j,val)
store(0,77);store(1,0)
store(0x2005,0);store(0x2005,0);store(0x2000,128);store(0x2001,30)
label('main');emit(0x4c,'main')
label('nmi')
store(0x2003,0);store(0x4014,2)
store(0x4016,1);store(0x4016,0)
emit(0xa2,8)
label('read');emit(0xad,0x16,0x40,0x4a,0x26,2,0xca,0xd0,'@read')
# D-pad left and right are the low two bits. Hold A to boost.
emit(0xa0,2,0x24,2,0x10,'@move',0xc8,0xc8)
label('move')
emit(0xa5,2,0x29,2,0xf0,'@right',0xad,3,2,0xc9,7,0x90,'@right',0xce,3,2)
label('right')
emit(0xa5,2,0x29,1,0xf0,'@endmove',0xad,3,2,0xc9,241,0xb0,'@endmove',0xee,3,2)
label('endmove');emit(0x88,0xd0,'@move')
for index,dy in [(4,2),(8,3)]:
    lab=str(index)
    emit(0xad,index,2,0x18,0x69,dy,0x8d,index,2,0xc9,229,0xb0,'@reset'+lab)
    emit(0xc9,198,0x90,'@end'+lab,0xc9,211,0xb0,'@end'+lab)
    emit(0xad,index+3,2,0x38,0xed,3,2,0x18,0x69,7,0xc9,15,0xb0,'@end'+lab)
    if index==4:
        emit(0xa2,13)
        label('carry');emit(0xfe,0,2,0xbd,0,2,0xc9,17,0x90,'@reset4',0xa9,7,0x9d,0,2,0x8a,0x18,0x69,4,0xaa,0xe0,25,0x90,'@carry')
    else:
        for j in [13,17,21]:store(0x200+j,7)
    label('reset'+lab)
    store(0x200+index,30)
    emit(0xa5,0,0x0a,0x0a,0x18,0x65,0,0x18,0x69,37,0x85,0,0x29,0xdf,0x18,0x69,12,0x8d,index+3,2)
    label('end'+lab)
emit(0x40)
label('palette')
emit(*([0x0f,0x01,0x12,0x31]*4+[0x0f,0x11,0x2c,0x30,0x0f,0x17,0x28,0x30,0x0f,0x05,0x16,0x36,0x0f,0x01,0x02,0x03]))
for pos,ref in refs:
    if ref.startswith('@'):
        delta=labels[ref[1:]]-(0xc001+pos);assert -128<=delta<=127
        code[pos]=delta&255
    else:code[pos:pos+2]=labels[ref].to_bytes(2,'little')
prg=code.ljust(16378,b'\xea')+b''.join(labels[k].to_bytes(2,'little') for k in ('nmi','reset','nmi'))
chrdata=bytearray(8192)
def tile(i,rows):
    for y,r in enumerate(rows):
        for x,c in enumerate(r):
            for p in [0,1]:chrdata[16*i+y+8*p]|=((int(c)>>p)&1)<<(7-x)
tile(1,['00033000','00033000','00233200','00233200','02333320','12322321','22011022','10022001'])
tile(2,['00022000','00233200','02333320','23333332','12333321','01233210','00122100','00011000'])
tile(3,['00222200','02233320','12332221','12222221','12211221','01222210','00111000','00000000'])
tile(5,['01']);tile(6,['00000','00200','02320','00200'])
for n,rows in enumerate([[14,17,19,21,25,17,14],[4,12,4,4,4,4,14],[14,17,1,2,4,8,31],[30,1,1,14,1,1,30],[2,6,10,18,31,2,2],[31,16,16,30,1,1,30],[14,16,16,30,17,17,14],[31,1,2,4,8,8,8],[14,17,17,14,17,17,14],[14,17,17,15,1,1,14],[15,16,16,14,1,1,30],[31,4,4,4,4,4,4],[14,17,17,31,17,17,17],[30,17,17,30,20,18,17],[16,16,16,16,16,16,31],[14,4,4,4,4,4,14],[17,25,25,21,19,19,17],[31,16,16,30,16,16,31]]):
    tile(n+7,['0'+format(r,'05b').replace('1','3') for r in rows])
rom=b'NES\x1a\x01\x01'+bytes(10)+prg+chrdata
assert len(rom)==24592
(out/'Starline.nes').write_bytes(rom)
(out/'cart.h').write_text('static const unsigned char cart[]={'+','.join(map(str,rom))+'};\n')
