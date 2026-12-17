"""On-screen controller prompts using the running game's USB status channel."""
import time,tkinter as tk,re
from calibrate import names,decode,root,here

def apply_mapping(s,header):
    for row,bit,idle,action in re.findall(r'\{(\d+),0x(\w+),0x(\w+),(\d+)\}',header):
        index=int(row)*16+int(bit,16).bit_length()-1
        s.write(bytes([77,int(action),index,int(bool(int(idle,16)))]))

def install(window,s):
    apply_mapping(s,(here/'controls.h').read_text())
    prompt=tk.Label(window,text='',font=('Segoe UI',15,'bold'),fg='#fce597',bg='#10182b')
    prompt.pack()
    def sample():
        s.write(b'B\0\0\0')
        rows=[]
        for i in (0,8):
            line=s.readline().decode('ascii').split()
            if line[:2]!=['ROWS',str(i)] or len(line)!=10:raise ValueError('USB sample missed')
            rows.extend(int(word,16) for word in line[2:])
        return rows
    def steps():
        button.configure(state='disabled')
        window.scanning=True
        s.timeout=1
        log=[]
        base=[65535]*4+[255]
        used=set()
        def pressed():
            return [(i,1<<j) for i,v in enumerate(sample()[:5]) for j in range(16)
                    if base[i]&~v&(1<<j)]
        def release():
            prompt.configure(text="Release all buttons")
            clean=0
            while clean<3:
                clean=0 if pressed() else clean+1
                yield 50
        try:
            yield 300
            s.reset_input_buffer()
            yield from release()
            for name in names:
                label=f"{len(used)+1}/12    Hold   {name}"
                prompt.configure(text=label)
                last=None
                while True:
                    keys=pressed()
                    if len(keys)==1 and keys[0] not in used:
                        if last==keys[0]:break
                        last=keys[0]
                    else:
                        last=None
                        prompt.configure(text='Release and try again' if keys else label)
                    yield 45
                i,bits=last
                used.add(last)
                log.extend([name,f'BITS {i:04X}{bits:04X}',f'IDLE {i:04X}{base[i]:04X}'])
                (root/'out/live-buttons.log').write_text('\n'.join(log)+'\n')
                yield from release()
            header=decode(log)
            (here/'controls.h').write_text(header)
            apply_mapping(s,header)
            prompt.configure(text='Handheld controls active')
        except (OSError,ValueError) as e:
            prompt.configure(text=str(e).replace('out/buttons.log','out/live-buttons.log'),wraplength=380)
        finally:
            (root/'out/live-buttons.log').write_text('\n'.join(log)+'\n')
            s.timeout=0
            window.scanning=False
            button.configure(state='normal')
    def scan():
        if getattr(window,'scanning',False):return
        gen=steps()
        def step():
            try:delay=next(gen)
            except StopIteration:return
            window.after(delay,step)
        step()
    button=tk.Button(window,text='Map handheld buttons',command=scan,font=('Segoe UI',10),padx=12,pady=5)
    button.pack(pady=(4,18))
    return scan
