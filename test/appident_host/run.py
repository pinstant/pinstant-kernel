"""Host test of appident.h (reserved org.pinstant.* ids, first-party rule)."""
from pathlib import Path
import os, subprocess, sys
root = Path(__file__).resolve().parents[2]
out = root / 'build'; out.mkdir(exist_ok=True)
exe = out / ('appident_test.exe' if os.name == 'nt' else 'appident_test')
subprocess.run([os.environ.get('CC', 'cc'), '-O1', '-g', '-Wall', '-Wextra', '-DHOST', str(root / 'test/appident_host/test_appident.c'), '-o', str(exe)], check=True)
sys.exit(subprocess.run([str(exe)]).returncode)
