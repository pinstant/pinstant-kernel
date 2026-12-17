from pathlib import Path
from elftools.elf.elffile import ELFFile
from unicorn import Uc,UC_ARCH_ARM,UC_MODE_ARM,UC_HOOK_CODE
from unicorn.arm_const import *
import struct,hashlib
from PIL import Image
out=Path(__file__).resolve().parents[2]/'native'
base=0x40008000
be=0x1e60000
pe=0x1c20890
def run(kind,mode):
    em=Uc(UC_ARCH_ARM,UC_MODE_ARM)
    em.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A7)
    em.mem_map(0x40000000,0x800000)
    em.mem_map(0x44000000,0x12c000)
    em.mem_map(0x1c20000,4096)
    em.mem_map(be,4096)
    def wr(a,v):em.mem_write(a,struct.pack('<I',v))
    def rd(a):return int.from_bytes(em.mem_read(a,4),'little')
    im=(out/(kind+'.boot')).read_bytes()
    n=int.from_bytes(im[8:12],'little')
    assert im[576:596]==hashlib.sha1(im[2048:2048+n]+struct.pack('<III',n,0,0)).digest()
    em.mem_write(base,im[2048:2048+n])
    saved={0x1c20064:4096,be+0x800:0x403,be+0x808:479<<16|639,be+0x818:479<<16|639,be+0x848:15360,be+0x858:0x71000000,be+0x860:0x20000,be+0x8a8:0xb00,pe:0x77777777,pe+4:0x77777777,pe+28:0xaaaa5555}
    if mode=='disabled':saved[0x1c20064]=0
    for a,v in saved.items():wr(a,v)
    wr(pe+16,0xffffffff)
    regs={UC_ARM_REG_R0:0,UC_ARM_REG_R1:0x123,UC_ARM_REG_R2:0x40000100,UC_ARM_REG_SP:0x4ffff000}
    for r,v in regs.items():em.reg_write(r,v)
    with (out/(kind+'.elf')).open('rb') as f:
        tick=ELFFile(f).get_section_by_name('.symtab').get_symbol_by_name('ticks')[0]['st_value']
    calls=0
    def clock(e,pc,size,data):
        nonlocal calls
        calls+=1
        assert rd(be+0x858)==0x20000000 and rd(be+0x848)==20480
        if calls==6:wr(pe+16,0xffffffff^((1<<9)|(1<<12)))
        if calls==11:
            image=Image.frombytes('RGB',(640,480),bytes(em.mem_read(0x44000000,640*480*4)),'raw','BGRX')
            assert image.getpixel((100,269))==(197,90,129)
            image.save(out/(kind+'-preview.png'))
            if kind=='standalone':em.emu_stop();return
            wr(pe+16,0xffffffef if mode=='start' else 0xffffffff)
        e.reg_write(UC_ARM_REG_R0,(0xff000000+calls*2400000)&0xffffffff)
        e.reg_write(UC_ARM_REG_PC,e.reg_read(UC_ARM_REG_LR))
    em.hook_add(UC_HOOK_CODE,clock,begin=tick,end=tick)
    em.emu_start(base,base+4 if kind=='test' else 0,count=25000000)
    if kind=='test':
        assert em.reg_read(UC_ARM_REG_PC)==base+4
        for r,v in regs.items():assert em.reg_read(r)==v
        for a,v in saved.items():assert rd(a)==v
    assert calls==dict(start=11,timeout=101,disabled=0,loop=11)[mode],calls
    print('PASS',kind,mode,calls)
for mode in ['start','timeout','disabled']:run('test',mode)
run('standalone','loop')
