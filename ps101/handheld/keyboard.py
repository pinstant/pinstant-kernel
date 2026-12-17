"""Focused USB keyboard window for a U01-launched Quake session."""
import sys
from pathlib import Path
import tkinter as tk
import serial
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from send import port

bindings=['Up','Down','Left','Right','Control_L','space','Return','Escape','a','d','slash',
          '1','2','3','4','5','6','7','8','Shift_L','Tab','y','n']
codes={name:i for i,name in enumerate(bindings)}
codes.update(w=0,s=1,Control_R=4,Shift_R=19,f=4)
held=set()
def report():
    bits=sum(1<<i for i in {codes[k] for k in held})
    s.write(b'K'+bits.to_bytes(3,'little'))
def clear(event=None):
    held.clear()
    try:report()
    except (OSError,ValueError):pass
def key(event):
    k=event.keysym
    if len(k)==1:k=k.lower()
    if k not in codes:return
    prior=k in held
    if event.type==tk.EventType.KeyPress:held.add(k)
    else:held.discard(k)
    if prior!=(k in held):report()
    return 'break'
def close():
    try:clear()
    finally:s.close();window.destroy()

def controls(window,stream):
    global s
    s=stream
    window.bind('<KeyPress>',key)
    window.bind('<KeyRelease>',key)
    window.bind('<FocusOut>',clear)
    window.focus_set()
if __name__=='__main__':
    window=tk.Tk()
    controls(window,serial.Serial(port(),115200,write_timeout=1,timeout=0))
    window.title('Pinstant  /  PS101')
    window.configure(bg='#10182b')
    tk.Label(window,text='Quake  ·  USB controls',fg='#42e6bf',bg='#10182b',font=('Segoe UI',17,'bold')).pack(padx=24,pady=14)
    tk.Label(window,text='Enter   Play      A + D together   Return to Home\n\nArrows   Move and turn       A / D   Strafe\nCtrl or F   Fire       Space   Jump       Shift   Run\n1–8   Select       Esc   Menu       Enter   Confirm',
        fg='white',bg='#10182b',font=('Segoe UI',11),justify='left').pack(padx=24,pady=(0,24))
    status=tk.Label(window,text='Checking the game…',fg='#42e6bf',bg='#10182b',font=('Consolas',10))
    status.pack(pady=(0,14))
    def update():
        if getattr(window,'scanning',False):
            window.after(500,update)
            return
        try:
            for line in s.read_all().decode('ascii','replace').splitlines():
                if line.startswith(('FRAME ','DASH ')):status.configure(text=line)
            s.write(b'?\0\0\0')
        except (OSError,ValueError):
            status.configure(text='USB disconnected')
            return
        window.after(1500,update)
    update()
    from livepad import install
    scan=install(window,s)
    if '--scan' in sys.argv:window.after(2500,scan)
    window.protocol('WM_DELETE_WINDOW',close)
    window.mainloop()
