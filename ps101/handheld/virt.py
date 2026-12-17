"""Local WSL QEMU frontend. Serial input, QMP framebuffer snapshots."""
from pathlib import Path
import os,sys,json,subprocess,tempfile,socket,time,threading,hashlib
root=Path(__file__).resolve().parents[1]
tools=Path.home()/'ps101-build/tools/usr'
pak=Path(os.environ.get('QUAKE_PAK',root/'out/PAK0.PAK'))
if hashlib.md5(pak.read_bytes()).hexdigest()!='5906e5998fc3d896ddaf5e6a62e03abb':raise SystemExit('Wrong PAK')
os.environ['LD_LIBRARY_PATH']=str(tools/'lib/x86_64-linux-gnu')
with tempfile.TemporaryDirectory() as tmp:
    addr=tmp+'/monitor'
    buf=tmp+'/screen'
    (Path(tmp)/'mode').write_bytes(b'PNIQ')
    with (root/'out/virt.log').open('wb') as log:
        p=subprocess.Popen([tools/'bin/qemu-system-arm','-L',tools/'share/qemu','-machine','virt','-cpu','cortex-a7',
           '-smp','1','-m','2048M','-nodefaults','-display','none','-monitor','none','-serial','stdio',
           '-nic','none','-no-reboot','-qmp','unix:'+addr+',server=on,wait=off',
           '-device',f'loader,file={root}/out/glquake.arm,force-raw=on,addr=0x8a000000',
           '-device',f'loader,file={pak},force-raw=on,addr=0x88000000',
           '-device',f'loader,file={tmp}/mode,force-raw=on,addr=0x87f00000',
           '-device',f'loader,file={root}/out/quake.bin,force-raw=on,addr=0x84000000,cpu-num=0'],
           stdin=subprocess.PIPE,stdout=log)
        def forward():
            while True:
                b=sys.stdin.buffer.read(4)
                if len(b)<4 or b==b'STOP':
                    p.terminate();return
                p.stdin.write(b);p.stdin.flush()
        threading.Thread(target=forward,daemon=True).start()
        try:
            for i in range(150):
                if Path(addr).exists():break
                time.sleep(.02)
            with socket.socket(socket.AF_UNIX) as sock:
                sock.connect(addr)
                f=sock.makefile('rwb')
                assert 'QMP' in json.loads(f.readline())
                def cmd(name,**args):
                    f.write(json.dumps(dict(execute=name,arguments=args)).encode()+b'\n');f.flush()
                    while True:
                        raw=f.readline()
                        if not raw:raise EOFError
                        resp=json.loads(raw)
                        if 'return' in resp:return
                        if 'error' in resp:raise RuntimeError(resp)
                cmd('qmp_capabilities')
                while p.poll() is None:
                    cmd('pmemsave',val=0xbf900000,size=2560*240,filename=buf)
                    sys.stdout.buffer.write(Path(buf).read_bytes())
                    sys.stdout.buffer.flush()
                    time.sleep(.052)
        except (BrokenPipeError,ConnectionResetError,EOFError):pass
        finally:
            if p.poll() is None:p.terminate()
            p.wait()
