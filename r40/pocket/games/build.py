"""Build independent R40 games. Does not need a firmware ELF."""
import hashlib,struct,sys,re,subprocess
from pathlib import Path
from elftools.elf.elffile import ELFFile
here=Path(__file__).resolve().parent
root=here.parents[3]
out=root/'native/pocket/games'
out.mkdir(exist_ok=True)
zig=root/'.tool/ziglang/zig'
name,title,*sources=sys.argv[1:]
if not re.fullmatch('[a-z][a-z0-9_-]{0,22}',name) or not re.fullmatch('[ -~]{1,47}',title) or not sources:
    sys.exit('Use a short lowercase name, printable ASCII title and one or more C sources')
exports=re.findall(r'^F\((\w+)\)',(here/'exports.inc').read_text(),re.M)
stub=out/'import.S'
stub.write_text('.syntax unified\n.arm\n'+''.join(f"""
.section .text.{f},"ax"
.global {f}
.type {f},%function
{f}:
    movw ip,#0
    movt ip,#0x4200
    ldr pc,[ip,#{4*i}]
""" for i,f in enumerate(exports)))
def run(*args):subprocess.run([zig,*args],check=True)
obj=[]
for i,src in enumerate([stub,*sources]):
    o=out/f'{name}-{i}.o'
    run('cc','-target','arm-freestanding-eabi','-mcpu=cortex_a7','-marm','-mfpu=neon-vfpv4','-mfloat-abi=softfp','-ffreestanding','-fno-stack-protector','-fno-pic','-fno-builtin','-fno-math-errno','-ffunction-sections','-fdata-sections','-O3',*[f'-I{root}/{d}' for d in ('kernel/src/libc/include','sdk/include','sdk/games/snake/src')],'-c',src,'-o',o)
    obj.append(o)
ld=['ld.lld','-T',here/'module.ld','--gc-sections',*obj]
run(*ld,'-o',out/(name+'.elf'))
run(*ld,'--oformat=binary','-o',out/(name+'.bin'))
with (out/(name+'.elf')).open('rb') as f:
    elf=ELFFile(f)
    entry=elf.header.e_entry-0x42100000
    size=max(s['sh_addr']+s['sh_size'] for s in elf.iter_sections() if s['sh_flags']&2)-0x42100000
blob=(out/(name+'.bin')).read_bytes()
assert entry%4==0 and 0<=entry<len(blob)<=size<=7*1024*1024
header=struct.pack('<8sIIII24s48s',b'R40ARMv1',1,len(blob),size,entry,name.encode(),title.encode())
package=header+hashlib.sha256(header+blob).digest()+blob
path=out/(name+'.r40')
path.write_bytes(package)
print(path,len(package),hashlib.sha256(package).hexdigest())
