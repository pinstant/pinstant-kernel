"""Build actual mini-dash pages and complete host scenarios, no kernel hardware."""
from pathlib import Path
import os,subprocess,shlex,sys
root=Path(__file__).resolve().parents[1]
out=root/'build';out.mkdir(exist_ok=True)
src=['test/context_tab_ui_test.c','src/kernel/sysui.c','src/kernel/sysui_glass.c','src/kernel/sysui_wifi.c','src/kernel/sysui_osk.c','src/kernel/sysui_devices.c','src/kernel/sysui_settings.c','src/kernel/os_settings.c','src/kernel/sysui_draw.c','src/kernel/sysui_glyph.c','src/kernel/pin_hints.c','src/kernel/sysui_power.c','src/kernel/sysui_engset.c','src/kernel/engset.c','src/kernel/sysui_font.c','src/kernel/sysui_media.c','src/kernel/media.c','src/kernel/guest.c','src/kernel/inputdev.c','src/kernel/keylayout.c','src/lib/json.c','src/ui/ui_atlas.c']
exe=out/('context_tab_ui.exe'if os.name=='nt'else'context_tab_ui')
subprocess.run([os.environ.get('CC','clang'),'-O1','-g','-Wall','-Wextra','-Wno-unused-parameter','-D_CRT_SECURE_NO_WARNINGS','-DHOST','-DGUEST_HOST','-I'+str(root/'src/kernel'),*shlex.split(os.environ.get('SANITIZE','')),*[str(root/s)for s in src],*(['-lm']if os.name!='nt'else[]),'-o',str(exe)],check=True)
subprocess.run([str(exe)],cwd=root,check=True)
try:
 from PIL import Image
 for p in out.glob('context_*.ppm'):Image.open(p).save(p.with_suffix('.png'))
except ImportError:pass
