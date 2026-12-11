#!/usr/bin/env python3
"""Viewer audio host regressions; optional MIXER_OBJECTS from test/audio/build.sh. GPL-2.0+."""
from pathlib import Path
import os,shlex,shutil,subprocess,sys
ROOT=Path(__file__).resolve().parents[2];os.chdir(ROOT)
OUT=ROOT/'build/test_view_audio'/sys.platform;OUT.mkdir(parents=True,exist_ok=True)
CC=os.environ.get('CC','clang')
FLAGS=['-O1','-g','-Wall','-Wextra','-Werror','-D_CRT_SECURE_NO_WARNINGS',*shlex.split(os.environ.get('TEST_CFLAGS',''))]
def run(name,args):
 r=subprocess.run(list(map(str,args)),capture_output=True,text=True,timeout=180)
 (OUT/(name+'.log')).write_text(r.stdout+r.stderr)
 print(r.stdout,end='');print(r.stderr,end='',file=sys.stderr)
 assert r.returncode==0 and 'runtime error:' not in r.stderr and 'Sanitizer' not in r.stderr,(name,r.returncode)
def build(name,sources,extra=()):
 exe=OUT/(name+('.exe' if os.name=='nt' else ''))
 run(name+'-compile',[CC,*FLAGS,*extra,*sources,'-o',exe]);run(name,[exe])
build('monitor',['test/view_audio/monitor_test.c'])
build('session',['test/view_audio/session_test.c','src/kernel/audio_monitor.c','src/net/view_audio.c'])
build('smp',['test/view_audio/smp_test.c','src/kernel/audio_monitor.c'],[] if os.name=='nt' else ['-pthread'])
run('auth',[sys.executable,'test/view_audio/auth_test.py'])
node=shutil.which('node')
if node:run('player',[node,'test/view_audio/player_test.js'])
else:print('Node player suite requires Node; run separately on the development host.')
objects=os.environ.get('MIXER_OBJECTS')
if objects:
 objs=sorted(str(p) for p in Path(objects).rglob('*.o'));assert objs,'build test/audio/build.sh first'
 sources=['test/view_audio/mixer_test.c','src/kernel/audio.c','src/kernel/audio_monitor.c','src/kernel/hdmi_audio.c','src/kernel/sine.c','src/kernel/uisnd.c',*objs]
 # Legacy mixer has host-only unused arguments; its existing suite uses -Wall.
 exe=OUT/('mixer.exe' if os.name=='nt' else 'mixer')
 run('mixer-compile',[CC,*FLAGS,'-Wno-unused-parameter','-DHOST','-Isrc/kernel',*sources,*([] if os.name=='nt' else ['-lm']),'-o',exe]);run('mixer',[exe])
