"""Host test of the SOC1 state (social.c): friends, the playing line, invites both ways."""
from pathlib import Path
import os, subprocess, sys
root = Path(__file__).resolve().parents[2]
out = root / 'build'; out.mkdir(exist_ok=True)
exe = out / ('social_test.exe' if os.name == 'nt' else 'social_test')
src = ['test/social_host/test_social.c', 'src/kernel/social.c']
subprocess.run([os.environ.get('CC', 'cc'), '-O1', '-g', '-Wall', '-Wextra', '-DHOST', *[str(root / s) for s in src], '-o', str(exe)], check=True)
sys.exit(subprocess.run([str(exe)]).returncode)
