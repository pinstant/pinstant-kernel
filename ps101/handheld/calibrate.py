"""Map keys only when the sampled signals uniquely identify each control."""
import subprocess,sys,os
from pathlib import Path
here=Path(__file__).resolve().parent
root=here.parent
names=['UP','DOWN','LEFT','RIGHT','A','B','X','Y','START','SELECT','L1','R1']
actions=[0,1,2,3,4,5,6,10,7,20,8,9]
def decode(lines):
    seen={n:[] for n in names}
    idle={}
    current=None
    for ln in lines:
        ln=ln.strip()
        if ln in names:current=ln
        if ln.startswith('BITS ') and current:
            v=int(ln.split()[1],16)
            seen[current].extend((v>>16,1<<i) for i in range(16) if v&(1<<i))
        if ln.startswith('IDLE '):
            v=int(ln.split()[1],16)
            idle[v>>16]=v&65535
    result=[]
    for name,action in zip(names,actions):
        unique=[sig for sig in seen[name] if sum(sig in hits for hits in seen.values())==1]
        keypads=[sig for sig in unique if sig[0]<5]
        if keypads:unique=keypads
        if len(unique)!=1:raise ValueError(f'{name} has no unique mapping. Inspect out/buttons.log')
        row,bit=unique[0]
        assert 0<=row<16 and row in idle
        result.append(f'    {{{row},0x{bit:04x},0x{idle[row]&bit:04x},{action}}}, /* {name} */')
    return 'static const struct { unsigned row,bit,idle,action; } pad[] = {\n'+'\n'.join(result)+'\n};\n'
if __name__=='__main__':
    os.chdir(root)
    subprocess.run(['wsl.exe','-d','Ubuntu','--exec','bash','handheld/probe.sh','-DBUTTONS'],check=True)
    print('Watch the handheld. Hold each named button until RELEASE.',flush=True)
    with subprocess.Popen([sys.executable,'-u','send.py','out/profile.pin','--run'],
                           stdout=subprocess.PIPE,text=True) as p:
        lines=[]
        for ln in p.stdout:
            print(ln,end='',flush=True)
            lines.append(ln)
    (root/'out/buttons.log').write_text(''.join(lines))
    if p.returncode or 'RETURN\n' not in lines:raise SystemExit('Incomplete test')
    (here/'controls.h').write_text(decode(lines))
    print('Controls mapped. Rebuild using bash handheld/build.sh in WSL.')
