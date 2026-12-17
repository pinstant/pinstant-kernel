from image import *
from elftools.elf.elffile import ELFFile
from unicorn import Uc,UC_ARCH_ARM,UC_MODE_ARM,UC_HOOK_CODE
from unicorn.arm_const import *
from PIL import Image
be=0x1e60000
pe=0x1c20890
base=0x40008000
def run(kind,mode):
    module=mode in ("module","damaged","invalid")
    em=Uc(UC_ARCH_ARM,UC_MODE_ARM)
    em.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A7)
    em.mem_map(0x40000000,0x5000000)
    em.mem_map(0x45000000,0xb000000)
    em.mem_map(0x1c00000,0x300000)
    def wr(a,v):em.mem_write(a,struct.pack('<I',v))
    def rd(a):return int.from_bytes(em.mem_read(a,4),'little')
    if "--binary-only" in sys.argv:
        # Simulate only the branch into the payload and the return address.
        # Never synthesize a flashable image or require the owner's Linux slot.
        if kind == "standalone":
            em.mem_write(base, (out/"standalone.bin").read_bytes())
        else:
            offset = 6 << 20
            wr(base, 0xea000000 + ((offset - 8) // 4))
            em.mem_write(base + offset, (out/(kind+".bin")).read_bytes())
    else:
        im=(out/(kind+'.boot')).read_bytes()
        n=int.from_bytes(im[8:12],'little')
        assert im[576:596]==hashlib.sha1(im[2048:2048+n]+struct.pack('<III',n,0,0)).digest()
        em.mem_write(base,im[2048:2048+n])
    saved={0x1c20064:4096,be+0x800:0x403,be+0x808:479<<16|639,be+0x818:479<<16|639,be+0x848:15360,be+0x858:0x71000000,be+0x860:0x20000,be+0x8a8:0xb00,pe:0x77777777,pe+4:0x77777777,pe+28:0xaaaa5555}
    for a,v in saved.items():wr(a,v)
    wr(pe+16,0xffffffff^(8192 if mode=='skip' else 0))
    regs={UC_ARM_REG_R0:0,UC_ARM_REG_R1:0x123,UC_ARM_REG_R2:0x40000100,UC_ARM_REG_SP:0x4ffff000}
    for r,v in regs.items():em.reg_write(r,v)
    with (out/(kind+'.elf')).open('rb') as f:
        symbols={s.name:s['st_value'] for s in ELFFile(f).get_section_by_name('.symtab').iter_symbols()}
    calls=0
    def clock(e,pc,size,data):
        nonlocal calls
        calls+=1
        e.reg_write(UC_ARM_REG_R0,(0xff000000+calls*240000)&0xffffffff)
        e.reg_write(UC_ARM_REG_PC,e.reg_read(UC_ARM_REG_LR))
    em.hook_add(UC_HOOK_CODE,clock,begin=symbols['ticks'],end=symbols['ticks'])
    frames=0;triggered=[0];seen=set()
    def pad(e,pc,size,data):
        if mode=='pulse' or module or mode in ('play','dash','keys','snake','card'):
            k=0
            if frames==4 and triggered[0]<4:
                k=4096 if mode=='pulse' else 1024 if module else {'play':2048,'dash':4096,'keys':16,'snake':1024,'card':4096}[mode]
                triggered[0]+=1
            if mode=='pulse':
                if frames in (6,8):k=256
                if frames in (10,12):k=64
                if frames in (14,18):k=4096
                if frames==21:k=2
                if frames>=24:k=32
            if mode=='play':
                if frames==7:k=16384
                if frames==9:k=65536
                if frames==11:k=2
                if frames>=14:k=32
            if mode=='card':
                if frames in (6,8):k=256
                if frames==10:k=64
                if frames==12:k=4096
                if frames==19:k=2
                if frames>=22:k=32
            if mode=='dash':
                if frames in (6,8):k=256
                if frames==10:k=4096
                if frames==16:k=2
                if frames>=19:k=32
            if module or mode=='snake':
                if frames==7:k=4096
                if frames==9:k=512
                if frames==14:k=2
                if frames>=18:k=32
            if mode=='keys':
                if frames==7:k=32768+131072
                if frames>=10:k=32
            if k in (4096,2,163840) and frames>4:
                if frames in seen:k=0
                else:seen.add(frames)
            wr(pe+16,0xffffffff^k)

    em.hook_add(UC_HOOK_CODE,pad,begin=symbols['buttons'],end=symbols['buttons'])
    if mode in ('pulse','card','installed') or module:
        from card_fixture import sectors
        blob=bytearray((Path(sys.argv[3]) if len(sys.argv)>3 and sys.argv[3] != "--binary-only" else out/'games/snake.r40').read_bytes()) if module or mode=='installed' else None
        if mode=='pulse':blob=(out/'games/pulse.r40').read_bytes()
        if mode=='damaged':blob[-1]^=1
        if mode=='invalid':blob[16:20]=b'\xff'*4
        disk=sectors((out/'Starline.nes').read_bytes(),blob,
                     (out/'games/pulse.r40').read_bytes() if mode=='installed' else None)
        def sector(e,pc,size,data):
            lba=e.reg_read(UC_ARM_REG_R0)
            e.mem_write(e.reg_read(UC_ARM_REG_R1),bytes(disk.get(lba,b'')).ljust(512,b'\0'))
            e.reg_write(UC_ARM_REG_R0,1)
            e.reg_write(UC_ARM_REG_PC,e.reg_read(UC_ARM_REG_LR))
        em.hook_add(UC_HOOK_CODE,sector,begin=symbols['read_sector'],end=symbols['read_sector'])
    if mode=='mounted':
        def mounted(e,pc,size,data):
            wr(base+report_offset+35*4,2)
            wr(base+report_offset+51*4,0x100000)
        em.hook_add(UC_HOOK_CODE,mounted,begin=symbols['menu'],end=symbols['menu'])
    def capture(e,pc,size,data):
        nonlocal frames
        frames+=1
        if kind=="standalone" and frames==4:
            e.emu_stop()
        if frames>25 and kind=="pocket":e.emu_stop()
        if kind=="bench" and frames in (4,63,67,70,73,76,79,82,85,88,91,98,102,103):modefile="bench"
        elif kind=="pocket" and frames<22:modefile=mode
        else:return
        if modefile:
            addr=rd(symbols["fb"])
            Image.frombytes("RGB",(640,480),bytes(em.mem_read(addr,640*480*4)),"raw","BGRX").save(out/f"{modefile}-{frames}.png")
    em.hook_add(UC_HOOK_CODE,capture,begin=symbols["flip"],end=symbols["flip"])
    try: em.emu_start(base,0 if kind=="standalone" else base+4,timeout=30000000)
    except Exception:
        pc=em.reg_read(UC_ARM_REG_PC);print(hex(pc),em.mem_read(pc,16).hex(),sorted([(v,k) for k,v in symbols.items() if v<=pc])[-4:]);raise
    if kind=="standalone":
        assert frames==4 and rd(0x43008000+55*4)==2 and rd(0x43008000+58*4)
        print("PASS standalone through dashboard splash")
        return
    assert em.reg_read(UC_ARM_REG_PC)==base+4,hex(em.reg_read(UC_ARM_REG_PC))
    for r,v in regs.items():assert em.reg_read(r)==v
    for a,v in saved.items():assert rd(a)==v
    data=struct.unpack('<128I',em.mem_read(base+report_offset,512))
    assert data[0]==0x50494e32 and data[15]!=0
    if kind!="probe" and mode!="skip":assert data[32]==2 and data[34]==12 and not data[124],data[32:]
    if mode=="card":
        assert data[57]==1 and data[43]==24592,data[35:59]
        names=[bytes(em.mem_read(symbols['names']+128*i,128)).split(b'\0')[0].lower() for i in range(3)]
        assert data[35]==2 and data[42]==3 and names==[b'starline',b'alpha.nes',b'zulu.nes'],(data[35:43],names)
    if mode=='pulse':
        assert data[93]==1 and data[85]>=2 and data[83]>=5,data[83:94]
    if module:
        assert data[83]>4 and data[85]>=2 and data[86],data[83:94]
        assert data[90]==(mode!='invalid') and data[92]==(mode=='damaged') and data[93]==(mode=='module'),data[90:94]
    if kind=="bench" and mode!="skip":assert data[57]==2 and data[83]==14 and data[85]==4 and data[86]>0 and not any(data[59:68]) and data[55]>=26,data[44:87]
    if kind in ("bench","smoke") and mode!="skip":assert data[44]==1 and data[46]==60 and data[47]==0x7aacf137 and data[48]==1,data[32:52]
    if kind=="pocket" and mode!="skip":
        assert data[55]>=2 and not data[56] and data[58]
        if mode in ("play","dash","snake"):assert data[57]
        if mode=="snake":assert data[83]>4 and data[85]>=2 and data[86]
    print("PASS",kind,mode,calls,frames,data[32:60])
    return data
if __name__=='__main__':run(sys.argv[1],sys.argv[2] if len(sys.argv)>2 else 'auto')
