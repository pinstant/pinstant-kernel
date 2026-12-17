"""Shared helpers for the background-on-workers host tests: lift production
function bodies out of the kernel sources and build them with sanitizers."""
from pathlib import Path
import os, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[2]
def body(path, signature, macro=False):
    s = (ROOT/path).read_text(); start = s.index(signature)
    if macro: return s[start:s.index('\n', start)]
    end = s.index('{', start)+1; depth = 1
    while depth: depth += (s[end] == '{')-(s[end] == '}'); end += 1
    return s[start:end]
def run(name, source, extra=()):
    with tempfile.TemporaryDirectory(prefix=name+'-') as tmp:
        p = Path(tmp)/'test.c'; p.write_text(source); exe = p.with_suffix('')
        subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
                        '-Wno-unused-function', '-Wno-unused-parameter', '-fsanitize=address,undefined', '-pthread',
                        *extra, str(p), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
