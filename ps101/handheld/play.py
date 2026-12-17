"""Run the PS101 ARM32 profile in a local desktop window via WSL."""
from pathlib import Path
from PIL import Image,ImageTk
import subprocess,sys,threading,tkinter as tk
from keyboard import controls
base=Path(__file__).resolve().parents[1]
p=subprocess.Popen(['wsl.exe','-d','Ubuntu','--exec','python3','handheld/virt.py'],cwd=base,
                  stdout=subprocess.PIPE,stdin=subprocess.PIPE,bufsize=-1)
class Input:
    def write(self,b):
        p.stdin.write(b)
        p.stdin.flush()
stream=Input()
def stop():
    try:stream.write(b'STOP')
    except (BrokenPipeError,OSError):pass
    p.stdin.close()
    p.stdout.close()
    p.wait(timeout=10)
def read():
    b=p.stdout.read(2560*240)
    if len(b)!=2560*240:raise EOFError
    return Image.frombytes('RGB',(640,480),b,'raw','BGR;16',1280,1).resize((320,240),Image.Resampling.NEAREST)
if '--test' in sys.argv:
    import re
    def player_y():
        matches=re.findall(rb'PLAYER -?\d+ (-?\d+) ',(base/'out/virt.log').read_bytes())
        return int(matches[-1]) if matches else None
    try:
        started=None
        for i in range(450):
            img=read()
            log=(base/'out/virt.log').read_bytes()
            if b'DASH focus=' in log and started is None:
                img.save(base/'out/dash.png')
                stream.write(b'K\x10\0\0')
                started=i
            if started and i==started+10:stream.write(b'K\0\0\0')
            if b'player entered the game' in log:break
        else:raise SystemExit('No game')
        stream.write(b'K\1\0\0')
        for i in range(170):
            img=read()
            if i==60:stream.write(b'K\0\0\0')
        img.save(base/'out/virt-check.png')
        print('PS101 frame',img.size)
        # The entry corridor runs along +Y. Check Down independently of
        # the physical keypad by sending action bit 1 to the real provider.
        forward=player_y()
        if forward is None or forward<=-352:raise SystemExit('No forward movement')
        stream.write(b'K\2\0\0')
        for i in range(200):
            read()
            y=player_y()
            if y is not None and y<forward-32:break
        else:raise SystemExit('Down did not move the player back')
        stream.write(b'K\0\0\0')
        print('PASS Down moved player back',forward,'->',y)
    finally:stop()
    sys.exit()
window=tk.Tk()
window.title('Pinstant   /   PS101   ·   ARM32 emulator')
window.configure(bg='#10182b')
screen=tk.Label(window,bg='black')
screen.pack()
tk.Label(window,text='Arrows   Move / turn      A D   Strafe      Ctrl   Fire      Space   Jump      Esc   Menu',
         fg='#f5f8ff',bg='#10182b',font=('Segoe UI',11),pady=10).pack()
controls(window,stream)
latest=None
def worker():
    global latest
    try:
        while True:latest=read()
    except (EOFError,ValueError,OSError):pass
def draw():
    global latest
    if latest is not None:
        img=latest;latest=None
        screen.image=ImageTk.PhotoImage(img.resize((960,720),Image.Resampling.NEAREST))
        screen.configure(image=screen.image)
    window.after(25,draw)
threading.Thread(target=worker,daemon=True).start()
draw()
try:window.mainloop()
finally:stop()
