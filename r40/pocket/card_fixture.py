"""Sparse, synthetic FAT32 p2 with unsorted and filtered entries. No device IO."""
import struct
def sectors(cart,module=None,second=None):
    p=1048576
    boot=bytearray(512)
    boot[:11]=b'\xeb\x58\x90MSDOS5.0'
    struct.pack_into('<HBHBHHBHHHIIIHHIHH',boot,11,512,8,32,2,0,0,248,0,63,255,p,1048576,1024,0,0,2,1,6)
    boot[82:90]=b'FAT32   '
    mbr=bytearray(512)
    mbr[466]=12
    struct.pack_into('<II',mbr,470,p,1048576)
    mbr[510:]=boot[510:]=b'\x55\xaa'
    def item(name,attr,cluster,size=0):
        data=bytearray(32)
        data[:11]=name.encode().ljust(11)
        data[11]=attr
        struct.pack_into('<HI',data,26,cluster,size)
        return data
    fat=bytearray(512)
    for i in range(12):struct.pack_into('<I',fat,i*4,i+1 if 5<=i<11 else 0x0fffffff)
    root=p+32+2048
    files=item('ZULU    NES',32,5,len(cart))+item('SECRET  NES',34,5,len(cart))
    files+=item('README  TXT',32,5,len(cart))+item('BAD     NES',32,5,8)+item('ALPHA   NES',32,5,len(cart))
    disk={0:mbr,p:boot,p+32:fat,root:item('ROMS',16,3),root+8:item('NES',16,4),root+16:files}
    for i in range(0,len(cart),512):disk[root+24+i//512]=cart[i:i+512]
    if module:
        disk[root]=item('PINSTANT',16,12)
        disk[root+80]=item('GAME    R40',32,13,len(module))
        end=13+(len(module)-1)//4096
        assert end<128
        for i in range(12,end+1):struct.pack_into('<I',fat,i*4,i+1 if 12<i<end else 0x0fffffff)
        for i in range(0,len(module),512):disk[root+88+i//512]=module[i:i+512]
        if second:
            assert len(second)<=4096
            disk[root+80]+=item('SECOND  R40',32,end+1,len(second))
            struct.pack_into('<I',fat,(end+1)*4,0x0fffffff)
            for i in range(0,len(second),512):disk[root+(end-1)*8+i//512]=second[i:i+512]
    return disk
