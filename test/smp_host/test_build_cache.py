"""Run production build_group with real host compiler and changed flags."""
from pathlib import Path
import os, subprocess, tempfile
root=Path(__file__).resolve().parents[2]
s=(root/'build.sh').read_text();a=s.index('build_group()');b=s.index('\nCOMMON=',a);function=s[a:b]
with tempfile.TemporaryDirectory(prefix='group-cache-') as temp:
    p=Path(temp);(p/'x.c').write_text('int value(void) { return VALUE; }\n');(p/'x.h').write_text('/* header */\n')
    (p/'main.c').write_text('extern int value(void); int main(void){return value()!=EXPECTED;}\n')
    def build(flags):
        script='set -euo pipefail\n'+function+'\nOUT="'+str(p)+'"; GSRCS="'+str(p/'x.c')+'"; OBJS=""; CC=(gcc)\n'
        script+='build_group obj "'+str(p/'x.h')+'" '+flags+'\n'
        return subprocess.run(['bash','-c',script],cwd=root,capture_output=True)
    (p/'obj').mkdir()
    assert build('-DVALUE=1').returncode==0
    obj=p/'obj/x.o';stamp=obj.stat().st_mtime_ns
    assert build('-DVALUE=1').returncode==0 and obj.stat().st_mtime_ns==stamp
    assert build('-DVALUE=2').returncode==0 and obj.stat().st_mtime_ns!=stamp
    subprocess.run(['gcc','-DEXPECTED=2',str(p/'main.c'),str(obj),'-o',str(p/'check')],check=True)
    subprocess.run([str(p/'check')],check=True)
    assert build('-DVALUE=3 -fintentional-invalid-flag').returncode!=0
    assert not (p/'obj/x.o.cmd').exists()
    assert build('-DVALUE=2').returncode==0
    print('production build_group: unchanged reuse, flag change, linked result, failed-command invalidation passed')
