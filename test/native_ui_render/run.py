"""Compile actual OS renderer/drawing/fonts/theme into native host fixtures."""
from pathlib import Path
import os,shlex,subprocess,tempfile,sys
root=Path(__file__).resolve().parents[2]
out=Path(sys.argv[1]).resolve() if len(sys.argv)>1 else Path(tempfile.mkdtemp(prefix='native-ui-images-'))
out.mkdir(parents=True,exist_ok=True)
exe=out/('native-ui.exe'if os.name=='nt'else'native-ui')
sources=['test/native_ui_render/test.c','src/kernel/native_ui_render.c','src/kernel/sysui_draw.c','src/kernel/sysui_font.c','src/kernel/guest.c','src/lib/json.c']
subprocess.run([os.environ.get('CC','clang'),'-O1','-g','-Wall','-Wextra','-Werror','-DGUEST_HOST','-D_CRT_SECURE_NO_WARNINGS',*shlex.split(os.environ.get('SANITIZE','')),'-I'+str(root/'src/kernel'),*[str(root/s)for s in sources],*(['-lm']if os.name!='nt'else[]),'-o',str(exe)],check=True)
subprocess.run([str(exe),str(out)],check=True)
try:
 from PIL import Image
 for p in out.glob('*.ppm'):Image.open(p).save(p.with_suffix('.png'))
except ImportError:pass
print(out)
